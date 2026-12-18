/**
 * @file
 * @brief Public C API: elk_build(), a whole context from one description, and elk_add_device(), one device of it.
 */
#include "api/elk_internal.h"
#if WITH_CONFIG
#include "config/config_scripts.h"
#endif

/** @brief Sets a failure for a description that could not even create a context. */
static elk_result_t __attribute__((format(printf, 1, 2)))
build_options_error(const char* fmt, ...)
{
	va_list	args;
	char	text[512];

	va_start(args, fmt);
	vsnprintf(text, sizeof(text), fmt, args);
	va_end(args);
	client_detached_errorf("%s", text);
	return ELK_ERR_INVALID;
}

/** @brief Destroys a half-built context, keeping its error for elk_last_error(NULL). */
static elk_result_t
build_abort(elk_t** out, elk_result_t code)
{
	char	error[sizeof((*out)->error)];

	snprintf(error, sizeof(error), "%s", (*out)->error[0] ? (*out)->error : "cannot build the context");
	elk_destroy(*out);
	*out = NULL;
	client_detached_errorf("%s", error);
	return code;
}

/** @brief Names an entry for an error: `devices[boiler]`, or `devices[0]` when it has no name. */
static void
entry_where(char* out, size_t size, const char* parent, const char* kind, const char* name, u32 index)
{
	char	entry[128];

	if (name && name[0])
		snprintf(entry, sizeof(entry), "%s[%s]", kind, name);
	else
		snprintf(entry, sizeof(entry), "%s[%u]", kind, index);
	if (parent && parent[0])
		snprintf(out, size, "%s.%s", parent, entry);
	else
		snprintf(out, size, "%s", entry);
}

/** @brief Builds the tables and identity of one description entry that points do not cover. */
static elk_result_t
build_device_data(elk_t* ctx, device_t* dev, const elk_device_options_t* d, const char* parent)
{
	elk_result_t	result;
	char		where[128];

	for (u32 j = 0; j < d->modbus.file_record_count; j++)
	{
		const elk_modbus_file_record_t*	r = &d->modbus.file_records[j];

		snprintf(where, sizeof(where), "%s.file_records[%u]", parent, j);
		result = elk_modbus_device_add_file_record(ctx, d->name, r);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->modbus.fifo_count; j++)
	{
		const elk_modbus_fifo_t*	f = &d->modbus.fifos[j];

		snprintf(where, sizeof(where), "%s.fifos[%u]", parent, j);
		result = elk_modbus_device_add_fifo(ctx, d->name, f);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->modbus.canopen_object_count; j++)
	{
		const elk_modbus_canopen_object_t*	o = &d->modbus.canopen_objects[j];

		snprintf(where, sizeof(where), "%s.canopen_objects[%u]", parent, j);
		result = elk_modbus_device_add_canopen_object(ctx, d->name, o);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->modbus.device_id_object_count; j++)
	{
		const elk_modbus_id_object_t*	o = &d->modbus.device_id_objects[j];
		const char*		error = NULL;

		snprintf(where, sizeof(where), "%s.device_id_objects[%u]", parent, j);
		if (!o->value)
			return fail(ctx, ELK_ERR_INVALID, "%s: value is required", where);
		/* Extended ids are checked on insert; a standard one would be overwritten silently. */
		for (u32 k = 0; k < j; k++)
		{
			if (d->modbus.device_id_objects[k].id == o->id)
				return fail(ctx, ELK_ERR_INVALID, "%s: object %u is configured more than once",
					    where, o->id);
		}
		error = device_add_id_object(dev, o->id, o->value);
		if (error)
			return fail(ctx, ELK_ERR_INVALID, "%s: object %u %s", where, o->id, error);
	}
	if (d->modbus.server_id_additional_data_size > DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX)
		return fail(ctx, ELK_ERR_INVALID, "%s.server_id_additional_data has %u bytes, at most %d fit",
			    parent, d->modbus.server_id_additional_data_size, DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX);
	if (d->modbus.com_event_log_count > DEVICE_MAX_COM_EVENTS)
		return fail(ctx, ELK_ERR_INVALID, "%s.com_event_log has %u events, at most %d fit",
			    parent, d->modbus.com_event_log_count, DEVICE_MAX_COM_EVENTS);
	if (d->modbus.server_id_additional_data_size)
		memcpy(dev->server_id_additional_data, d->modbus.server_id_additional_data, d->modbus.server_id_additional_data_size);
	dev->server_id_additional_data_size = (u8)d->modbus.server_id_additional_data_size;
	if (d->modbus.com_event_log_count)
		memcpy(dev->com_events, d->modbus.com_event_log, d->modbus.com_event_log_count);
	dev->com_event_log_count = (u16)d->modbus.com_event_log_count;
	dev->server_id        = d->modbus.server_id;
	dev->exception_status = d->modbus.exception_status;
	dev->com_status       = d->modbus.com_status;
	if (d->modbus.has_run_indicator)
		dev->run_indicator = d->modbus.run_indicator;
	return ELK_OK;
}

/** @brief Fills a device that device_add_empty() added: points, tables, functions, custom faults, any-unit and endpoints. */
static elk_result_t
build_device(elk_t* ctx, const elk_device_options_t* d, const char* device_where)
{
	device_t*	dev;
	elk_result_t	result;
	char		where[256];

	dev = find_device_named(ctx, d->name);
	if (!dev)
		return entry_fail(ctx, ELK_ERR_INVALID, device_where);
	for (u32 j = 0; j < d->point_count; j++)
	{
		entry_where(where, sizeof(where), device_where, "points", d->points[j].name, j);
		result = elk_device_add_point(ctx, d->name, &d->points[j]);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	result = build_device_data(ctx, dev, d, device_where);
	if (result != ELK_OK)
		return result;
	for (u32 j = 0; j < d->function_count; j++)
	{
		snprintf(where, sizeof(where), "%s.functions[%u]", device_where, j);
		result = elk_device_add_function(ctx, d->name, &d->functions[j]);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	if (device_find_topic_without_prefix(dev) != DEVICE_MAX_POINTS)
	{
		u32	j = device_find_topic_without_prefix(dev);

		entry_where(where, sizeof(where), device_where, "points", d->points[j].name, j);
		return fail(ctx, ELK_ERR_INVALID,
			    "%s: the point has an mqtt topic but the device has no mqtt prefix (an MQTT id)", where);
	}
	for (u32 j = 0; j < d->custom_fault_count; j++)
	{
		snprintf(where, sizeof(where), "%s.custom_faults[%u]", device_where, j);
		for (u32 k = 0; k < j; k++)
		{
			if (d->custom_faults[k].name &&
			    d->custom_faults[j].name &&
			    strcmp(d->custom_faults[k].name, d->custom_faults[j].name) == 0)
				return fail(ctx, ELK_ERR_INVALID, "%s: custom_faults[%u] has the same name '%s'",
					    where, k, d->custom_faults[j].name);
		}
		result = elk_set_custom_fault(ctx, d->name, &d->custom_faults[j]);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	if (d->modbus.any_unit)
	{
		snprintf(where, sizeof(where), "%s.any_unit", device_where);
		result = elk_modbus_device_set_any_unit(ctx, d->name, true);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->endpoint_count; j++)
	{
		entry_where(where, sizeof(where), device_where, "endpoints", d->endpoints[j], j);
		if (!d->endpoints[j])
			return fail(ctx, ELK_ERR_INVALID, "%s: endpoint name is NULL", where);
		result = elk_device_add_endpoint(ctx, d->name, d->endpoints[j]);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	return ELK_OK;
}

#if WITH_CONFIG
/** @brief Copies the names of the remotes of @p ctx for the script compiler; returns the bit set of the MQTT ones. */
static u8
known_remotes(const elk_t* ctx, char (*known)[REMOTE_NAME_MAX])
{
	u8	mqtt = 0;

	for (u32 i = 0; i < ctx->remotes.count; i++)
	{
		memcpy(known[i], ctx->remotes.remotes[i]->name, REMOTE_NAME_MAX);
		if (ctx->remotes.remotes[i]->mqtt)
			mqtt |= (u8)(1u << i);
	}
	return mqtt;
}
#endif

/** @brief True when the device description holds script text: machines or point actions. */
static bool
device_has_scripts(const elk_device_options_t* d)
{
	return d->machine_count > 0 ||
	       d->point_action_count > 0;
}

/**
 * @brief Compiles the machines and point actions of a device, and the defined actions they may name.
 *
 * Runs once the device has its points, its gateway and (in a build) its endpoints, because the
 * machines are seeded like the first endpoint that serves the device.
 */
static elk_result_t
build_scripts(elk_t* ctx, const elk_device_options_t* d, const char* const* defines, u32 define_count,
	      const elk_endpoint_options_t* described, u32 described_count, const char* device_where)
{
#if WITH_CONFIG
	device_t*		dev = find_device_named(ctx, d->name);
	arena_t*		scratch;
	script_action_t*	actions = NULL;
	script_set_t		set = { .dev = dev, .machines = d->machines, .machine_count = d->machine_count };
	char			known[REMOTE_MAX][REMOTE_NAME_MAX];
	u8			known_mqtt;
	char			text[sizeof(ctx->error)];
	char			where[256];
	elk_result_t		result = ELK_OK;
	bool			seeded = false;

	if (!dev)
		return entry_fail(ctx, ELK_ERR_INVALID, device_where);
	if (!device_has_scripts(d) &&
	    define_count == 0)
		return ELK_OK;
	scratch = ARENA_ALLOC();
	if (!scratch)
		return fail(ctx, ELK_ERR_NOMEM, "%s: out of memory allocating scratch arena", device_where);
	if (d->point_action_count)
	{
		actions = ARENA_PUSH_ARRAY_ALIGNED(scratch, script_action_t, d->point_action_count, 16);
		if (!actions)
		{
			arena_release(scratch);
			return fail(ctx, ELK_ERR_NOMEM, "%s: out of memory reading the point actions", device_where);
		}
	}
	for (u32 i = 0; i < d->point_action_count; i++)
	{
		const elk_point_action_t*	a = &d->point_actions[i];

		if (a->trigger != ELK_ACTION_ON_READ &&
		    a->trigger != ELK_ACTION_ON_WRITE)
		{
			snprintf(where, sizeof(where), "%s.point_actions[%u]", device_where, i);
			arena_release(scratch);
			return fail(ctx, ELK_ERR_INVALID, "%s: trigger is neither ELK_ACTION_ON_READ nor ELK_ACTION_ON_WRITE", where);
		}
		actions[i] = (script_action_t){ .point = a->point, .event = (action_event_t)a->trigger, .body = a->body };
	}
	set.actions = actions;
	set.action_count = d->point_action_count;
	known_mqtt = known_remotes(ctx, known);
	/* The seed is that of the first endpoint, in the order of the description, that serves the device. */
	for (u32 k = 0; k < described_count && !seeded; k++)
	{
		for (u32 i = 0; i < d->endpoint_count && !seeded; i++)
		{
			if (d->endpoints[i] &&
			    described[k].name &&
			    strcmp(described[k].name, d->endpoints[i]) == 0)
			{
				set.seed = described[k].seed;
				seeded = true;
			}
		}
	}
	for (u32 i = 0; !described_count && i < d->endpoint_count && !set.seed; i++)
	{
		elk_endpoint_options_t	o;

		if (d->endpoints[i] &&
		    elk_get_endpoint_options(ctx, d->endpoints[i], &o) == ELK_OK)
			set.seed = o.seed;
	}
	if (!config_scripts_apply(scratch, defines, define_count, (const char (*)[REMOTE_NAME_MAX])known,
				  ctx->remotes.count, known_mqtt, &set, text, sizeof(text)))
	{
		snprintf(where, sizeof(where), "%s", device_where);
		result = fail(ctx, ELK_ERR_INVALID, "%s: %s", where, text);
	}
	arena_release(scratch);
	return result;
#else
	(void)defines;
	(void)described;
	(void)described_count;
	if (!device_has_scripts(d) &&
	    define_count == 0)
		return ELK_OK;
	return fail(ctx, ELK_ERR_UNSUPPORTED, "%s: machines and point actions need config support (built with WITH_CONFIG=0)",
		    device_where);
#endif
}

elk_result_t
api_script_fault(elk_t* ctx, device_t* dev, const fault_custom_t* fault, const char* run, const char* other)
{
#if WITH_CONFIG
	arena_t*	scratch = ARENA_ALLOC();
	char		known[REMOTE_MAX][REMOTE_NAME_MAX];
	char		text[sizeof(ctx->error)];
	bool		ok;
	u8		mqtt;

	if (!scratch)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory allocating scratch arena");
	mqtt = known_remotes(ctx, known);
	/* The compiler may change the fault: it gets its own copy. */
	{
		fault_custom_t	copy = *fault;

		ok = config_script_fault(scratch, (const char (*)[REMOTE_NAME_MAX])known, ctx->remotes.count, mqtt,
					 dev, &copy, run, other, text, sizeof(text));
	}
	arena_release(scratch);
	return ok ? ELK_OK : fail(ctx, ELK_ERR_INVALID, "custom fault '%s': %s", fault->name, text);
#else
	(void)dev;
	(void)fault;
	(void)run;
	(void)other;
	return fail(ctx, ELK_ERR_UNSUPPORTED, "a custom fault script needs config support (built with WITH_CONFIG=0)");
#endif
}

elk_result_t
api_script_function(elk_t* ctx, device_t* dev, const elk_function_t* function)
{
#if WITH_CONFIG
	arena_t*	scratch = ARENA_ALLOC();
	char		known[REMOTE_MAX][REMOTE_NAME_MAX];
	char		text[sizeof(ctx->error)];
	bool		ok;
	u8		mqtt;

	if (!scratch)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory allocating scratch arena");
	mqtt = known_remotes(ctx, known);
	ok = config_script_function(scratch, (const char (*)[REMOTE_NAME_MAX])known, ctx->remotes.count, mqtt, dev,
				    function->name, function->id.modbus, function->cases, text, sizeof(text));
	arena_release(scratch);
	return ok ? ELK_OK : fail(ctx, ELK_ERR_INVALID, "function '%s': %s", function->name, text);
#else
	(void)dev;
	(void)function;
	return fail(ctx, ELK_ERR_UNSUPPORTED, "function cases need config support (built with WITH_CONFIG=0)");
#endif
}

/** @brief The text of what is wrong with the arrays of a device description, or NULL. */
static const char*
device_options_error(const elk_device_options_t* d, const char* where, char* out, size_t size)
{
	if (d->point_count > ELK_MAX_POINTS)
		snprintf(out, size, "%s has %u points, at most %d fit", where, d->point_count, ELK_MAX_POINTS);
	else if (d->point_count && !d->points)
		snprintf(out, size, "%s.point_count is not 0 but points is NULL", where);
	else if (d->endpoint_count && !d->endpoints)
		snprintf(out, size, "%s.endpoint_count is not 0 but endpoints is NULL", where);
	else if (d->function_count && !d->functions)
		snprintf(out, size, "%s.function_count is not 0 but functions is NULL", where);
	else if (d->custom_fault_count && !d->custom_faults)
		snprintf(out, size, "%s.custom_fault_count is not 0 but custom_faults is NULL", where);
	else if (d->machine_count && !d->machines)
		snprintf(out, size, "%s.machine_count is not 0 but machines is NULL", where);
	else if (d->point_action_count && !d->point_actions)
		snprintf(out, size, "%s.point_action_count is not 0 but point_actions is NULL", where);
	else if (d->modbus.file_record_count && !d->modbus.file_records)
		snprintf(out, size, "%s.file_record_count is not 0 but file_records is NULL", where);
	else if (d->modbus.fifo_count && !d->modbus.fifos)
		snprintf(out, size, "%s.fifo_count is not 0 but fifos is NULL", where);
	else if (d->modbus.canopen_object_count && !d->modbus.canopen_objects)
		snprintf(out, size, "%s.canopen_object_count is not 0 but canopen_objects is NULL", where);
	else if (d->modbus.device_id_object_count && !d->modbus.device_id_objects)
		snprintf(out, size, "%s.device_id_object_count is not 0 but device_id_objects is NULL", where);
	else if (d->modbus.server_id_additional_data_size && !d->modbus.server_id_additional_data)
		snprintf(out, size, "%s.server_id_additional_data_size is not 0 but server_id_additional_data is NULL", where);
	else if (d->modbus.com_event_log_count && !d->modbus.com_event_log)
		snprintf(out, size, "%s.com_event_log_count is not 0 but com_event_log is NULL", where);
	else
		return NULL;
	return out;
}

/** @brief elk_add_device(); with `scripts` false the machines and point actions are left for the caller (a build). */
static elk_result_t
add_device(elk_t* ctx, const elk_device_options_t* d, bool scripts)
{
	char		where[128];
	char		text[256];
	char		error[sizeof(ctx->error)];
	elk_result_t	result;
	LOCK(ctx);

	if (!d)
		return fail(ctx, ELK_ERR_INVALID, "the device options are required");
	entry_where(where, sizeof(where), NULL, "devices", d->name, 0);
	if (device_options_error(d, where, text, sizeof(text)))
		return fail(ctx, ELK_ERR_INVALID, "%s", text);
	result = device_add_empty(ctx, d->name, d->ids, ELK_PROTOCOL_COUNT);
	if (result != ELK_OK)
		return entry_fail(ctx, result, where);

	result = build_device(ctx, d, where);
	/* A gateway needs its remote, and a gateway device takes no points. */
	if (result == ELK_OK &&
	    d->modbus.gateway.remote)
	{
		char	gateway_where[160];

		snprintf(gateway_where, sizeof(gateway_where), "%s.gateway", where);
		result = elk_modbus_device_set_gateway(ctx, d->name, &d->modbus.gateway);
		if (result != ELK_OK)
			result = entry_fail(ctx, result, gateway_where);
	}
	if (result == ELK_OK &&
	    scripts)
		result = build_scripts(ctx, d, NULL, 0, NULL, 0, where);
	/* A fault is checked against the endpoints that serve the device; elk_build() sets them again once those exist. */
	for (u32 f = 0; result == ELK_OK && d->faults && f < d->fault_count; f++)
	{
		char	fault_where[192];

		snprintf(fault_where, sizeof(fault_where), "%s.faults[%u]", where, f);
		result = elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_DEVICE, d->name }, &d->faults[f]);
		if (result != ELK_OK)
			result = entry_fail(ctx, result, fault_where);
	}
	if (result != ELK_OK)
	{
		/* All or nothing: a device that failed half way is not left in the context. */
		snprintf(error, sizeof(error), "%s", ctx->error);
		elk_remove_device(ctx, d->name);
		snprintf(ctx->error, sizeof(ctx->error), "%s", error);
	}
	return result;
}

elk_result_t
elk_add_device(elk_t* ctx, const elk_device_options_t* d)
{
	return add_device(ctx, d, true);
}

/** @brief The most a build reserves up front; the arena still chains when a description needs more. */
#define BUILD_ARENA_MAX	MB(256)

/** @brief Bytes a description reserves before it is built, from its device, endpoint and remote counts. */
static u32
build_arena_reserve(const elk_options_t* options)
{
	u64	bytes = sizeof(elk_t) + PAGE_SIZE;

	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];

		bytes += device_arena_bytes(d->point_count);
		/* File records and FIFO queues are copied; a FIFO reserves its full capacity. */
		for (u32 j = 0; d->modbus.file_records && j < d->modbus.file_record_count; j++)
			bytes += (u64)d->modbus.file_records[j].count * sizeof(u16);
		bytes += (u64)d->modbus.fifo_count * DEVICE_MAX_FIFO_VALUES * sizeof(u16);
	}
	bytes += (u64)options->endpoint_count * (sizeof(api_endpoint_t) + endpoint_arena_bytes());
	bytes += (u64)options->remote_count * remote_hub_arena_bytes();
	/* Faults, function codes and custom faults are small but their tables are per entry. */
	bytes += (u64)(options->device_count + options->endpoint_count + options->remote_count) * PAGE_SIZE;
	return (u32)ALIGN(MIN(bytes, (u64)BUILD_ARENA_MAX), PAGE_SIZE);
}

elk_result_t
elk_build(const elk_options_t* options, elk_t** out)
{
	elk_result_t		result;
	elk_t*			ctx;
	char			where[256];

	if (!out)
		return build_options_error("the context output is required");
	*out = NULL;
	if (!options)
		return build_options_error("options are required");
	if (options->device_count > ELK_MAX_DEVICES)
		return build_options_error("the options have %u devices, at most %d fit",
					options->device_count, ELK_MAX_DEVICES);
	if (options->endpoint_count > ELK_MAX_ENDPOINTS)
		return build_options_error("the options have %u endpoints, at most %d fit",
					options->endpoint_count, ELK_MAX_ENDPOINTS);
	if (options->remote_count > ELK_MAX_REMOTES)
		return build_options_error("the options have %u remotes, at most %d fit",
					options->remote_count, ELK_MAX_REMOTES);
	if (options->device_count && !options->devices)
		return build_options_error("device_count is not 0 but devices is NULL");
	if (options->endpoint_count && !options->endpoints)
		return build_options_error("endpoint_count is not 0 but endpoints is NULL");
	if (options->remote_count && !options->remotes)
		return build_options_error("remote_count is not 0 but remotes is NULL");
	if (options->defined_action_count && !options->defined_actions)
		return build_options_error("defined_action_count is not 0 but defined_actions is NULL");
	if (options->tui_ms &&
	    (options->tui_ms < 10 || options->tui_ms > 60000))
		return build_options_error("tui_ms must be 0 or 10 to 60000");
	for (u32 i = 0; i < options->device_count; i++)
	{
		char	device_where[80];
		char	text[256];

		entry_where(device_where, sizeof(device_where), NULL, "devices", options->devices[i].name, i);
		if (device_options_error(&options->devices[i], device_where, text, sizeof(text)))
			return build_options_error("%s", text);
	}

	result = context_create(out, build_arena_reserve(options));
	if (result != ELK_OK)
		return result;
	ctx = *out;

	/* The remotes come first: a gateway device names its remote. */
	for (u32 i = 0; i < options->remote_count; i++)
	{
		const elk_remote_options_t*	r = &options->remotes[i];

		entry_where(where, sizeof(where), NULL, "remotes", r->name, i);
		if (!r->name || !r->name[0])
			return build_abort(out, fail(ctx, ELK_ERR_INVALID, "%s.name is required", where));
		result = elk_add_remote(ctx, r->name, &r->options, &r->device);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, where));
	}

	for (u32 i = 0; i < options->device_count; i++)
	{
		result = add_device(ctx, &options->devices[i], false);
		if (result != ELK_OK)
			return build_abort(out, result);
	}

	for (u32 i = 0; i < options->endpoint_count; i++)
	{
		entry_where(where, sizeof(where), NULL, "endpoints", options->endpoints[i].name, i);
		result = options->check_only ? elk_endpoint_check(ctx, &options->endpoints[i]) :
					       elk_add_endpoint(ctx, &options->endpoints[i]);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, where));
	}

	/* An endpoint name that names no endpoint of the description is a typo: that device would be served by nothing. */
	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];
		char				device_where[80];

		entry_where(device_where, sizeof(device_where), NULL, "devices", d->name, i);
		for (u32 j = 0; j < d->endpoint_count; j++)
		{
			bool	found = false;

			for (u32 k = 0; k < options->endpoint_count && !found; k++)
				found = options->endpoints[k].name && strcmp(options->endpoints[k].name, d->endpoints[j]) == 0;
			if (found)
				continue;
			entry_where(where, sizeof(where), device_where, "endpoints", d->endpoints[j], j);
			return build_abort(out, fail(ctx, ELK_ERR_INVALID, "%s: no endpoint of the description has this id",
						     where));
		}
	}

	/* Device faults are checked against the endpoint transports: set them again now that the endpoints exist. */
	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];
		char				device_where[80];

		if (!d->faults)
			continue;
		entry_where(device_where, sizeof(device_where), NULL, "devices", d->name, i);
		for (u32 f = 0; f < d->fault_count; f++)
		{
			snprintf(where, sizeof(where), "%s.faults[%u]", device_where, f);
			result = elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_DEVICE, d->name }, &d->faults[f]);
			if (result != ELK_OK)
				return build_abort(out, entry_fail(ctx, result, where));
		}
	}

	/* Machines and point actions come last: they are seeded by the endpoint that serves the device. */
	for (u32 i = 0; i < options->device_count; i++)
	{
		char	device_where[80];

		entry_where(device_where, sizeof(device_where), NULL, "devices", options->devices[i].name, i);
		result = build_scripts(ctx, &options->devices[i], options->defined_actions, options->defined_action_count,
				       options->endpoints, options->endpoint_count, device_where);
		if (result != ELK_OK)
			return build_abort(out, result);
	}

	if (options->tui_ms)
	{
		result = elk_set_tui(ctx, options->tui_ms);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, "tui"));
	}
	return ELK_OK;
}

