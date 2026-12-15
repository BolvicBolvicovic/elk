/**
 * @file
 * @brief Public C API: elk_build(), a whole context from one description.
 */
#include "api/elk_internal.h"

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

	for (u32 j = 0; j < d->file_record_count; j++)
	{
		const elk_file_record_t*	r = &d->file_records[j];

		snprintf(where, sizeof(where), "%s.file_records[%u]", parent, j);
		result = elk_device_add_file_record(ctx, d->name, r->file, r->record, r->count, r->values);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->fifo_count; j++)
	{
		const elk_fifo_t*	f = &d->fifos[j];

		snprintf(where, sizeof(where), "%s.fifos[%u]", parent, j);
		result = elk_device_add_fifo(ctx, d->name, f->address, f->count, f->values);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->canopen_object_count; j++)
	{
		const elk_canopen_object_t*	o = &d->canopen_objects[j];

		snprintf(where, sizeof(where), "%s.canopen_objects[%u]", parent, j);
		result = elk_device_add_canopen_object(ctx, d->name, o->node, o->index, o->subindex,
						       o->length, o->data);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->device_id_object_count; j++)
	{
		const elk_id_object_t*	o = &d->device_id_objects[j];
		const char*		error = NULL;

		snprintf(where, sizeof(where), "%s.device_id_objects[%u]", parent, j);
		if (!o->value)
			return fail(ctx, ELK_ERR_INVALID, "%s: value is required", where);
		/* Extended ids are checked on insert; a standard one would be overwritten silently. */
		for (u32 k = 0; k < j; k++)
		{
			if (d->device_id_objects[k].id == o->id)
				return fail(ctx, ELK_ERR_INVALID, "%s: object %u is configured more than once",
					    where, o->id);
		}
		error = device_add_id_object(dev, o->id, o->value);
		if (error)
			return fail(ctx, ELK_ERR_INVALID, "%s: object %u %s", where, o->id, error);
	}
	if (d->server_id_additional_data_len > DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX)
		return fail(ctx, ELK_ERR_INVALID, "%s.server_id_additional_data has %u bytes, at most %d fit",
			    parent, d->server_id_additional_data_len, DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX);
	if (d->com_event_log_count > DEVICE_MAX_COM_EVENTS)
		return fail(ctx, ELK_ERR_INVALID, "%s.com_event_log has %u events, at most %d fit",
			    parent, d->com_event_log_count, DEVICE_MAX_COM_EVENTS);
	if (d->server_id_additional_data_len)
		memcpy(dev->server_id_additional_data, d->server_id_additional_data, d->server_id_additional_data_len);
	dev->server_id_additional_data_len = (u8)d->server_id_additional_data_len;
	if (d->com_event_log_count)
		memcpy(dev->com_events, d->com_event_log, d->com_event_log_count);
	dev->com_event_log_count = (u16)d->com_event_log_count;
	dev->server_id        = d->server_id;
	dev->exception_status = d->exception_status;
	dev->com_status       = d->com_status;
	if (d->has_run_indicator)
		dev->run_indicator = d->run_indicator;
	return ELK_OK;
}

/**
 * @brief Adds one device of a description to the context, with everything that needs no remote
 *        and no endpoint: the gateway and the faults are set after those exist.
 */
static elk_result_t
build_device(elk_t* ctx, const elk_device_options_t* d, const char* device_where)
{
	device_t*	dev;
	elk_result_t	result;
	char		where[256];

	result = elk_add_device(ctx, &d->id, d->name);
	if (result != ELK_OK)
		return entry_fail(ctx, result, device_where);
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
			    "%s: the point has an mqtt topic but the device has no mqtt prefix (id.mqtt)", where);
	}
	for (u32 j = 0; j < d->custom_fault_count; j++)
	{
		snprintf(where, sizeof(where), "%s.custom_faults[%u]", device_where, j);
		for (u32 k = 0; k < j; k++)
		{
			if (strncmp(d->custom_faults[k].name, d->custom_faults[j].name,
				    sizeof(d->custom_faults[j].name)) == 0)
				return fail(ctx, ELK_ERR_INVALID, "%s: custom_faults[%u] has the same name '%.*s'",
					    where, k, (int)sizeof(d->custom_faults[j].name),
					    d->custom_faults[j].name);
		}
		result = elk_device_set_custom_fault(ctx, d->name, &d->custom_faults[j]);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	if (d->any_unit)
	{
		snprintf(where, sizeof(where), "%s.any_unit", device_where);
		result = elk_device_set_any_unit(ctx, d->name, true);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	for (u32 j = 0; j < d->endpoint_count; j++)
	{
		entry_where(where, sizeof(where), device_where, "endpoints", d->endpoints[j], j);
		if (!d->endpoints[j])
			return fail(ctx, ELK_ERR_INVALID, "%s: endpoint id is NULL", where);
		result = elk_device_add_endpoint(ctx, d->name, d->endpoints[j]);
		if (result != ELK_OK)
			return entry_fail(ctx, result, where);
	}
	return ELK_OK;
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
		for (u32 j = 0; d->file_records && j < d->file_record_count; j++)
			bytes += (u64)d->file_records[j].count * sizeof(u16);
		bytes += (u64)d->fifo_count * DEVICE_MAX_FIFO_VALUES * sizeof(u16);
	}
	bytes += (u64)options->endpoint_count * (sizeof(elk_endpoint_t) + endpoint_arena_bytes());
	bytes += (u64)options->remote_count * remote_hub_arena_bytes();
	/* Faults, function codes and custom faults are small but their tables are per entry. */
	bytes += (u64)(options->device_count + options->endpoint_count + options->remote_count) * PAGE_SIZE;
	return (u32)ALIGN(MIN(bytes, (u64)BUILD_ARENA_MAX), PAGE_SIZE);
}

elk_result_t
elk_build(elk_t** out, const elk_options_t* options)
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
	if (options->tui_ms &&
	    (options->tui_ms < 10 || options->tui_ms > 60000))
		return build_options_error("tui_ms must be 0 or 10 to 60000");
	for (u32 i = 0; i < options->device_count; i++)
	{
		char	device_where[80];

		entry_where(device_where, sizeof(device_where), NULL, "devices", options->devices[i].name, i);
		if (options->devices[i].point_count > ELK_MAX_POINTS)
			return build_options_error("%s has %u points, at most %d fit", device_where,
						options->devices[i].point_count, ELK_MAX_POINTS);
		if (options->devices[i].point_count && !options->devices[i].points)
			return build_options_error("%s.point_count is not 0 but points is NULL", device_where);
		if (options->devices[i].endpoint_count && !options->devices[i].endpoints)
			return build_options_error("%s.endpoint_count is not 0 but endpoints is NULL", device_where);
		if (options->devices[i].function_count && !options->devices[i].functions)
			return build_options_error("%s.function_count is not 0 but functions is NULL", device_where);
		if (options->devices[i].custom_fault_count && !options->devices[i].custom_faults)
			return build_options_error("%s.custom_fault_count is not 0 but custom_faults is NULL", device_where);
		if (options->devices[i].file_record_count && !options->devices[i].file_records)
			return build_options_error("%s.file_record_count is not 0 but file_records is NULL", device_where);
		if (options->devices[i].fifo_count && !options->devices[i].fifos)
			return build_options_error("%s.fifo_count is not 0 but fifos is NULL", device_where);
		if (options->devices[i].canopen_object_count && !options->devices[i].canopen_objects)
			return build_options_error("%s.canopen_object_count is not 0 but canopen_objects is NULL", device_where);
		if (options->devices[i].device_id_object_count && !options->devices[i].device_id_objects)
			return build_options_error("%s.device_id_object_count is not 0 but device_id_objects is NULL", device_where);
		if (options->devices[i].server_id_additional_data_len && !options->devices[i].server_id_additional_data)
			return build_options_error("%s.server_id_additional_data_len is not 0 but server_id_additional_data is NULL", device_where);
		if (options->devices[i].com_event_log_count && !options->devices[i].com_event_log)
			return build_options_error("%s.com_event_log_count is not 0 but com_event_log is NULL", device_where);
	}

	result = context_create(out, build_arena_reserve(options));
	if (result != ELK_OK)
		return result;
	ctx = *out;

	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];
		char				device_where[80];

		entry_where(device_where, sizeof(device_where), NULL, "devices", d->name, i);
		result = build_device(ctx, d, device_where);
		if (result != ELK_OK)
			return build_abort(out, result);
	}

	for (u32 i = 0; i < options->remote_count; i++)
	{
		const elk_remote_options_t*	r = &options->remotes[i];

		entry_where(where, sizeof(where), NULL, "remotes", r->name, i);
		if (!r->name || !r->name[0])
			return build_abort(out, fail(ctx, ELK_ERR_INVALID, "%s.name is required", where));
		result = elk_context_add_remote(ctx, r->name, &r->options, r->unit_id);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, where));
	}

	/* A gateway needs its remote, and a gateway device takes no points, so it is set here. */
	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];
		char				device_where[80];

		if (!d->gateway)
			continue;
		entry_where(device_where, sizeof(device_where), NULL, "devices", d->name, i);
		snprintf(where, sizeof(where), "%s.gateway", device_where);
		result = elk_device_set_gateway(ctx, d->name, d->gateway, d->gateway_unit);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, where));
	}

	for (u32 i = 0; i < options->endpoint_count; i++)
	{
		elk_endpoint_t*	endpoint;

		entry_where(where, sizeof(where), NULL, "endpoints", options->endpoints[i].id, i);
		result = elk_endpoint_create(ctx, &options->endpoints[i], &endpoint);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, where));
	}

	/* An endpoint id that names no endpoint of the description is a typo: that device would be served by nothing. */
	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];
		char				device_where[80];

		entry_where(device_where, sizeof(device_where), NULL, "devices", d->name, i);
		for (u32 j = 0; j < d->endpoint_count; j++)
		{
			bool	found = false;

			for (u32 k = 0; k < options->endpoint_count && !found; k++)
				found = options->endpoints[k].id && strcmp(options->endpoints[k].id, d->endpoints[j]) == 0;
			if (found)
				continue;
			entry_where(where, sizeof(where), device_where, "endpoints", d->endpoints[j], j);
			return build_abort(out, fail(ctx, ELK_ERR_INVALID, "%s: no endpoint of the description has this id",
						     where));
		}
	}

	/* Device faults are checked against the endpoint transports, so they come after the endpoints. */
	for (u32 i = 0; i < options->device_count; i++)
	{
		const elk_device_options_t*	d = &options->devices[i];
		char				device_where[80];

		if (!d->faults)
			continue;
		entry_where(device_where, sizeof(device_where), NULL, "devices", d->name, i);
		for (u32 kind = 0; kind < ELK_FAULT_KIND_COUNT; kind++)
		{
			if (!d->faults[kind])
				continue;
			snprintf(where, sizeof(where), "%s.faults[%s]", device_where, FAULT_KIND_NAMES[kind]);
			result = elk_device_set_fault(ctx, d->name, (elk_fault_kind_t)kind, d->faults[kind]);
			if (result != ELK_OK)
				return build_abort(out, entry_fail(ctx, result, where));
		}
	}

	if (options->tui_ms)
	{
		result = elk_set_tui(ctx, options->tui_ms);
		if (result != ELK_OK)
			return build_abort(out, entry_fail(ctx, result, "tui"));
	}
	return ELK_OK;
}

