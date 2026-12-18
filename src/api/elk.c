/**
 * @file
 * @brief Public C API (include/elk.h): a thin top layer over config (optional), device,
 *        endpoint and util.
 *
 * Nothing else includes this module. Handles are structs pushed on the context arena, so the
 * API itself never calls malloc.
 */
#include "util/step.h"
#include "api/elk_internal.h"

/** @brief The public enums are mapped by value, so they must match the internal ones. */
_Static_assert((int)TUI_MAX_DEVICES == (int)ENDPOINT_MAX_DEVICES, "tui and context device limits differ");
_Static_assert(ELK_MAX_POINTS == DEVICE_MAX_POINTS, "public and internal point limits differ");
_Static_assert(ELK_MAX_DEVICE_FUNCTIONS == DEVICE_MAX_FUNCTIONS, "public and internal function limits differ");
_Static_assert((int)ELK_MAX_CUSTOM_FAULTS == (int)FAULT_MAX_CUSTOM &&
	       (int)ELK_MAX_CUSTOM_FAULT_NAME == (int)FAULT_CUSTOM_NAME_MAX &&
	       (int)ELK_MAX_CUSTOM_FAULT_FCS == (int)FAULT_MAX_FCS &&
	       (int)ELK_MAX_FAULT_STEPS == (int)TRIGGER_MAX_STEPS,
	       "public and internal custom fault limits differ");
_Static_assert((int)ELK_MODBUS_COIL == (int)SPACE_COIL &&
	       (int)ELK_MODBUS_DISCRETE == (int)SPACE_DISCRETE &&
	       (int)ELK_MODBUS_INPUT == (int)SPACE_INPUT &&
	       (int)ELK_MODBUS_HOLDING == (int)SPACE_HOLDING &&
	       (int)ELK_MODBUS_SPACE_COUNT == (int)SPACE_COUNT, "space enum");
_Static_assert((int)ELK_TYPE_U16 == (int)VT_U16 && (int)ELK_TYPE_S16 == (int)VT_S16 &&
	       (int)ELK_TYPE_U32 == (int)VT_U32 && (int)ELK_TYPE_S32 == (int)VT_S32 &&
	       (int)ELK_TYPE_F32 == (int)VT_F32 && (int)ELK_TYPE_BOOL == (int)VT_BOOL &&
	       (int)ELK_TYPE_U64 == (int)VT_U64 && (int)ELK_TYPE_S64 == (int)VT_S64 &&
	       (int)ELK_TYPE_F64 == (int)VT_F64 && (int)ELK_TYPE_STRING == (int)VT_STRING,
	       "value type enum");
_Static_assert((int)ELK_BYTES_BIG == (int)BYTES_BIG &&
	       (int)ELK_BYTES_LITTLE == (int)BYTES_LITTLE, "byte order enum");
_Static_assert((int)ELK_WORDS_HIGH_FIRST == (int)WORDS_HIGH_FIRST &&
	       (int)ELK_WORDS_LOW_FIRST == (int)WORDS_LOW_FIRST, "word order enum");
_Static_assert((int)ELK_POINT_STATIC == (int)POINT_STATIC &&
	       (int)ELK_POINT_RAMP == (int)POINT_RAMP, "point kind enum");
_Static_assert((int)ELK_RAMP_WRAP == (int)RAMP_WRAP &&
	       (int)ELK_RAMP_BOUNCE == (int)RAMP_BOUNCE &&
	       (int)ELK_RAMP_HOLD == (int)RAMP_HOLD, "ramp mode enum");
_Static_assert((int)ELK_PARITY_NONE == (int)PARITY_NONE &&
	       (int)ELK_PARITY_EVEN == (int)PARITY_EVEN &&
	       (int)ELK_PARITY_ODD == (int)PARITY_ODD &&
	       (int)ELK_PARITY_MARK == (int)PARITY_MARK &&
	       (int)ELK_PARITY_SPACE == (int)PARITY_SPACE, "parity enum");
_Static_assert((int)ELK_LOG_DEBUG == (int)LOG_LEVEL_DEBUG &&
	       (int)ELK_LOG_INFO == (int)LOG_LEVEL_INFO &&
	       (int)ELK_LOG_WARN == (int)LOG_LEVEL_WARN &&
	       (int)ELK_LOG_OFF == (int)LOG_LEVEL_OFF, "log level enum");
_Static_assert((int)ELK_FAULT_KIND_COUNT == (int)FAULT_KIND_COUNT + 2, "fault kind enum");
_Static_assert((int)ELK_MAX_DEVICES == (int)ENDPOINT_MAX_DEVICES, "device limit");
_Static_assert(sizeof(((elk_device_info_t*)0)->functions) /
	       sizeof(((elk_device_info_t*)0)->functions[0]) == DEVICE_MAX_FUNCTIONS,
	       "custom function code limit");
_Static_assert((int)ELK_LOG_TEXT == (int)LOG_FORMAT_TEXT &&
	       (int)ELK_LOG_JSON == (int)LOG_FORMAT_JSON, "log format enum");

_Static_assert((int)ELK_MAX_REMOTES == (int)REMOTE_MAX, "remote limit");

#define VERSION_STRING_(a, b, c)	#a "." #b "." #c
#define VERSION_STRING(a, b, c)		VERSION_STRING_(a, b, c)


/** @brief Records a failure message in the context and returns the code, so callers can `return fail(...)`. */
elk_result_t
fail(elk_t* ctx, elk_result_t code, const char* fmt, ...)
{
	va_list	args;

	if (!ctx)
		return code;
	va_start(args, fmt);
	vsnprintf(ctx->error, sizeof(ctx->error), fmt, args);
	va_end(args);
	return code;
}

const char*
elk_last_error(const elk_t* ctx)
{
	return ctx ? ctx->error : client_detached_error();
}

const char*
elk_version(void)
{
	return VERSION_STRING(ELK_VERSION_MAJOR, ELK_VERSION_MINOR, ELK_VERSION_PATCH);
}

/** @brief Creates a context whose arena reserves @p reserve bytes. */
elk_result_t
context_create(elk_t** out, u32 reserve)
{
	/* ARENA_ALLOC() sets every default, so naming a field again overrides it. */
#pragma GCC diagnostic push
#ifdef __clang__
#pragma GCC diagnostic ignored "-Winitializer-overrides"
#else
#pragma GCC diagnostic ignored "-Woverride-init"
#endif
	arena_t*	arena = ARENA_ALLOC(
		.reserve_size	= reserve,
		.commit_size	= MIN(reserve, ARENA_COMMIT_SIZE_DEFAULT));
#pragma GCC diagnostic pop
	elk_t*	ctx   = NULL;

	*out = NULL;
	if (arena)
		ctx = ARENA_PUSH_ARRAY_ALIGNED(arena, elk_t, 1, 16);
	if (!ctx)
	{
		if (arena)
			arena_release(arena);
		client_detached_errorf("out of memory mapping the context arena");
		return ELK_ERR_NOMEM;
	}
	if (!os_mutex_init(&ctx->lock))
	{
		arena_release(arena);
		client_detached_errorf("cannot create the context lock");
		return ELK_ERR_NOMEM;
	}
	ctx->arena      = arena;
	ctx->device_names = name_map_new(arena, ENDPOINT_MAX_DEVICES);
	if (!ctx->device_names)
	{
		arena_release(arena);
		client_detached_errorf("out of memory mapping the context arena");
		return ELK_ERR_NOMEM;
	}
	remote_hub_init(&ctx->remotes);
	ctx->remotes.health_sink = &ctx->health_sink;
	*out = ctx;
	return ELK_OK;
}

elk_result_t
elk_create(elk_t** out)
{
	return context_create(out, ARENA_RESERVE_SIZE_DEFAULT);
}

void
elk_destroy(elk_t* ctx)
{
	if (!ctx)
		return;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] && ctx->endpoints[i]->in_use)
			elk_remove_endpoint(ctx, ctx->endpoints[i]->strings.id);
	}
	tui_close(&ctx->tui);
	remote_hub_close(&ctx->remotes);
	os_mutex_destroy(&ctx->lock);
	arena_release(ctx->arena);	/* the context lives in its own arena */
}


#if WITH_CONFIG
static elk_result_t	load_config(elk_t* ctx, const char* text, const char* source, elk_options_t* out);

elk_result_t
elk_load_config(elk_t* ctx, elk_config_source_t source, const char* path_or_text, elk_options_t* out)
{
	arena_t*	scratch;
	const char*	text;
	elk_result_t	result;
	LOCK(ctx);

	if (out)
		*out = (elk_options_t){ 0 };
	switch (source) {
	case ELK_CONFIG_TEXT: {
		return load_config(ctx, path_or_text, NULL, out);
	} break;
	case ELK_CONFIG_FILE: {
		scratch = ARENA_ALLOC();
		if (!scratch)
			return fail(ctx, ELK_ERR_NOMEM, "out of memory allocating scratch arena");
		text = path_or_text ? readfile(scratch, path_or_text) : NULL;
		result = text ? load_config(ctx, text, path_or_text, out) :
				fail(ctx, ELK_ERR_CONFIG, "cannot read file '%s'", path_or_text ? path_or_text : "(null)");
		arena_release(scratch);
		return result;
	} break;
	default: {
		return fail(ctx, ELK_ERR_INVALID, "unknown config source %d", (int)source);
	} break;
	}
}

static elk_result_t
load_config(elk_t* ctx, const char* text, const char* source, elk_options_t* out)
{
	config_t	loaded;
	arena_t*	scratch = ARENA_ALLOC();
	char		known[REMOTE_MAX][REMOTE_NAME_MAX];
	u8		known_mqtt = 0;
	elk_client_t*	clients[REMOTE_MAX] = { NULL };
	u32		pos;
	u32		remotes_before;
	elk_result_t	error   = ELK_ERR_CONFIG;
	LOCK(ctx);

	pos = arena_pos(ctx->arena);
	remotes_before = ctx->remotes.count;
	if (!scratch)
		return fail(ctx, ELK_ERR_NOMEM, "out of memory allocating scratch arena");
	for (u32 i = 0; i < ctx->remotes.count; i++)
	{
		memcpy(known[i], ctx->remotes.remotes[i]->name, REMOTE_NAME_MAX);
		if (ctx->remotes.remotes[i]->mqtt)
			known_mqtt |= (u8)(1u << i);
	}
	if (!text)
	{
		error = fail(ctx, ELK_ERR_INVALID, "config text is required");
		goto done;
	}
	if (!config_load(ctx->arena, scratch, text, source, (const char (*)[REMOTE_NAME_MAX])known,
			 ctx->remotes.count, known_mqtt, &loaded))
	{
		fail(ctx, ELK_ERR_CONFIG, "%s", loaded.error);
		goto done;
	}
	if (ctx->device_count + loaded.device_count > ENDPOINT_MAX_DEVICES)
	{
		fail(ctx, ELK_ERR_CONFIG, "too many devices (max %d per context)", ENDPOINT_MAX_DEVICES);
		goto done;
	}
	for (u32 i = 0; i < loaded.device_count; i++)
	{
		if (device_find_unit_conflict(ctx->devices, ctx->device_count, loaded.devices[i]))
		{
			fail(ctx, ELK_ERR_CONFIG, "unit id %u is already used by another device",
			     loaded.devices[i]->unit_id);
			goto done;
		}
		if (find_device_named(ctx, loaded.devices[i]->name))
		{
			fail(ctx, ELK_ERR_CONFIG, "device name '%s' is already used by another device",
			     loaded.devices[i]->name);
			goto done;
		}
	}
	for (u32 i = 0; i < loaded.device_count; i++)
	{
		const device_t*	dev = loaded.devices[i];
		u32		point = 0;
		u32		other_point = 0;
		const device_t*	owner = device_find_mqtt_clash(ctx->devices, ctx->device_count, dev,
								       dev->mqtt_prefix, &point, &other_point);

		if (owner)
		{
			char	path[DEVICE_MQTT_PATH_MAX];

			device_mqtt_path(dev->mqtt_prefix, dev->points[point].mqtt_topic, path);
			fail(ctx, ELK_ERR_CONFIG, "devices '%s' and '%s' publish the same mqtt topic '%s'",
			     owner->name, dev->name, path);
			goto done;
		}
	}
	for (u32 i = 0; i < loaded.device_count; i++)
	{
		const device_t*	clash = loaded.devices[i]->any_unit ?
			device_find_any_unit_clash(ctx->devices, ctx->device_count, loaded.devices[i]) : NULL;

		if (clash)
		{
			fail(ctx, ELK_ERR_CONFIG,
			     "devices '%s' and '%s' both set any-unit; only one device may answer every unit id",
			     clash->name, loaded.devices[i]->name);
			goto done;
		}
	}
	/* Open every client before the context takes any remote. */
	for (u32 i = 0; i < loaded.remote_count; i++)
	{
		const elk_remote_options_t*	r = &loaded.remotes[i];

		if (remote_open(ctx, r->name, &r->options, &r->device, &clients[i]) != ELK_OK)
		{
			char	where[REMOTE_NAME_MAX + 16];

			snprintf(where, sizeof(where), "remote '%s'", r->name);
			entry_fail(ctx, ELK_ERR_CONFIG, where);
			goto done;
		}
	}
	for (u32 i = 0; i < loaded.remote_count; i++)
	{
		const elk_remote_options_t*	r = &loaded.remotes[i];
		elk_client_t*			client = clients[i];

		clients[i] = NULL;
		if (remote_commit(ctx, r->name, &r->options, &r->device, client) != ELK_OK)
		{
			error = ELK_ERR_CONFIG;
			goto done;
		}
	}
	/* The terminal UI belongs to the context: a config turns it on even with no endpoint. */
	if (loaded.tui_ms &&
	    !tui_open(&ctx->tui, ctx->arena, loaded.tui_ms))
	{
		fail(ctx, ELK_ERR_NOMEM, "out of memory opening the terminal UI");
		goto done;
	}
	if (out)
	{
		elk_endpoint_options_t*	endpoints = loaded.endpoint_count ?
			ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, elk_endpoint_options_t, loaded.endpoint_count, 16) : NULL;

		if (loaded.endpoint_count &&
		    !endpoints)
		{
			fail(ctx, ELK_ERR_NOMEM, "out of memory keeping the endpoints of the config");
			goto done;
		}
		for (u32 i = 0; i < loaded.endpoint_count; i++)
		{
			const elk_fault_t*	faults = NULL;
			u32			count  = 0;

			if (api_export_faults(ctx, &loaded.endpoints[i].faults, &faults, &count) != ELK_OK)
				goto done;
			endpoints[i]             = loaded.endpoints[i].options;
			endpoints[i].faults      = faults;
			endpoints[i].fault_count = count;
		}
		*out = (elk_options_t){ .endpoints = endpoints, .endpoint_count = loaded.endpoint_count,
					.tui_ms = loaded.tui_ms };
	}
	for (u32 i = 0; i < loaded.device_count; i++)
		device_adopt(ctx, loaded.devices[i]);
	if (out)
	{
		elk_device_options_t*	devices = loaded.device_count ?
			ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, elk_device_options_t, loaded.device_count, 16) : NULL;
		elk_remote_options_t*	remotes = loaded.remote_count ?
			ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, elk_remote_options_t, loaded.remote_count, 16) : NULL;
		const char**		defined = loaded.defined_action_count ?
			ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, const char*, loaded.defined_action_count, 16) : NULL;
		elk_result_t		exported = ELK_OK;

		if ((loaded.device_count && !devices) ||
		    (loaded.remote_count && !remotes) ||
		    (loaded.defined_action_count && !defined))
			exported = fail(ctx, ELK_ERR_NOMEM, "out of memory keeping the description of the config");
		for (u32 i = 0; exported == ELK_OK && i < loaded.device_count; i++)
			exported = api_export_device(ctx, loaded.devices[i], &devices[i]);
		if (exported != ELK_OK)
		{
			/* Nothing of the file stays in the context when its description cannot be kept. */
			for (u32 i = 0; i < loaded.device_count; i++)
				elk_remove_device(ctx, loaded.devices[i]->name);
			error = exported;
			goto done;
		}
		if (remotes)
			memcpy(remotes, loaded.remotes, loaded.remote_count * sizeof(*remotes));
		if (defined)
			memcpy(defined, loaded.defined_actions, loaded.defined_action_count * sizeof(*defined));
		out->devices = devices;
		out->device_count = loaded.device_count;
		out->remotes = remotes;
		out->remote_count = loaded.remote_count;
		out->defined_actions = defined;
		out->defined_action_count = loaded.defined_action_count;
	}
	error = ELK_OK;

done:
	/* Give back what a rejected load took from the context: its remotes live in that arena. */
	if (error != ELK_OK)
	{
		remote_hub_truncate(&ctx->remotes, remotes_before);
		arena_pop_to(ctx->arena, pos);
	}
	for (u32 i = 0; i < REMOTE_MAX; i++)
		client_free(clients[i]);
	arena_release(scratch);
	return error;
}
#else
elk_result_t
elk_load_config(elk_t* ctx, elk_config_source_t source, const char* path_or_text, elk_options_t* out)
{
	LOCK(ctx);
	(void)source;
	(void)path_or_text;
	if (out)
		*out = (elk_options_t){ 0 };
	return fail(ctx, ELK_ERR_UNSUPPORTED, "built without config support");
}
#endif

uint64_t
elk_now_ms(void)
{
	return os_now_ms();
}

void
elk_modbus_rtu_timing(uint32_t baud, uint32_t frame_gap_ms, uint32_t* t35_us, uint32_t* gap_ms)
{
	if (t35_us)
		*t35_us = rtu_t35_us(baud);
	if (gap_ms)
		*gap_ms = rtu_effective_gap_ms(frame_gap_ms, baud);
}

/** @brief One frame of elk_run(): the devices tick and the endpoints are polled together. */
enum
{
	ELK_FRAME_MS = 10,
};

/* Appends what the remotes wait on to the gathered table of the context. */
static void
gather_remotes(elk_t* ctx)
{
	net_poll_group_t* group = &ctx->group;

	group->count += remote_hub_gather(&ctx->remotes, &group->entries[group->count],
					  NET_OBS_GROUP_MAX - group->count, os_now_ms(),
					  &group->timeout_ms);
}

/**
 * @brief The one wait of a frame: what the endpoints gathered plus the remotes, without the lock.
 *        The remotes are handled when it returns. False if the wait failed.
 */
static bool
frame_wait(elk_t* ctx, int max_wait_ms, bool* waited)
{
	net_poll_group_t*	group = &ctx->group;
	int			timeout;
	int			rc;

	gather_remotes(ctx);
	timeout = group->timeout_ms < 0 ? 1000 : group->timeout_ms;
	if (max_wait_ms >= 0 &&
	    max_wait_ms < timeout)
		timeout = max_wait_ms;
	os_mutex_unlock(&ctx->lock);
	rc = os_wait(group->entries, group->count, timeout);
	os_mutex_lock(&ctx->lock);
	*waited = rc >= 0;
	if (rc < 0)
	{
		if (os_interrupted())
			return true;
		LOG_WARN("poll failed: %s", os_last_error_text());
		return false;
	}
	remote_hub_pump(&ctx->remotes, os_now_ms());
	return true;
}

/**
 * @brief Runs the gather phase of a group step for `endpoints` and copies the wait table out.
 *
 * Returns ELK_ERR_INVALID (nothing copied) if `cap` is too small. The timeout is 0 when a
 * gathered step already reports done/error (stop requested), so the host steps at once.
 */
static elk_result_t
poll_fds_of(elk_t* ctx, endpoint_t* const* endpoints, u32 n, elk_poll_fd_t* out, size_t cap,
	    size_t* count, int* timeout_ms)
{
	net_poll_group_t*	group = &ctx->group;
	u32			present = 0;
	u32			live  = 0;
	bool			ready = false;
	bool			remotes_alone;

	group->phase      = NET_POLL_GATHER;
	group->count      = 0;
	group->timeout_ms = -1;
	for (u32 i = 0; i < n; i++)
	{
		endpoint_t* s = endpoints[i];

		if (!s)
			continue;
		present++;
		if (s->done)
			continue;
		s->obs.group = group;
		if (endpoint_step(s, -1) == STEP_CONTINUE)
			live++;
		else
			ready = true;
		s->obs.group = NULL;
	}
	/* With no endpoint at all the remotes still have descriptors and deadlines of their own. */
	remotes_alone = !present && ctx->remotes.count && !ctx->stopped;
	if (live ||
	    remotes_alone)
		gather_remotes(ctx);
	*count      = group->count;
	*timeout_ms = (ready || (!live && !remotes_alone)) ? 0 : (group->timeout_ms < 0 || group->timeout_ms > 1000) ? 1000 : group->timeout_ms;
	if (group->count > cap)
		return fail(ctx, ELK_ERR_INVALID, "poll table needs %u entries, got room for %zu", group->count, cap);
	*count = 0;
	for (u32 i = 0; i < group->count; i++)
	{
		const os_wait_entry_t* e = &group->entries[i];

		if (!os_socket_valid(e->fd))
			continue;
		/* A COM port on Windows: the host cannot watch it, so it steps again soon instead. */
		if (!os_wait_watchable(e->fd))
		{
			if (*timeout_ms > OS_WAIT_POLL_MS)
				*timeout_ms = OS_WAIT_POLL_MS;
			continue;
		}
		out[(*count)++] = (elk_poll_fd_t){
			.fd     = (uint64_t)e->fd,
			.events = ((e->events & OS_WAIT_IN) ? ELK_POLL_IN : 0) |
				  ((e->events & OS_WAIT_OUT) ? ELK_POLL_OUT : 0),
		};
	}
	return ELK_OK;
}

elk_result_t
elk_poll_fds(elk_t* ctx, elk_poll_fd_t* out, size_t cap, size_t* count, int* timeout_ms)
{
	endpoint_t*	endpoints[ELK_MAX_ENDPOINTS] = { NULL };
	elk_result_t	rc;
	LOCK(ctx);

	if (!ctx ||
	    !count ||
	    !timeout_ms ||
	    (!out && cap))
		return ELK_ERR_INVALID;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] &&
		    ctx->endpoints[i]->in_use)
			endpoints[i] = &ctx->endpoints[i]->endpoint;
	}
	rc = poll_fds_of(ctx, endpoints, ELK_MAX_ENDPOINTS, out, cap, count, timeout_ms);
	if (rc == ELK_OK &&
	    ctx->device_count &&
	    !ctx->stopped)
	{
		/* The host wakes at least once per frame to move the devices, idle endpoints or not. */
		bool any = false;

		for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
			any = any || (ctx->endpoints[i] && ctx->endpoints[i]->in_use);
		if ((!any && !ctx->remotes.count) ||
		    *timeout_ms > ELK_FRAME_MS)
			*timeout_ms = ELK_FRAME_MS;
	}
	if (rc == ELK_OK &&
	    ctx->tui.interval_ms)
	{
		u32 due = tui_wait_ms(&ctx->tui, os_now_ms());

		if ((u32)*timeout_ms > due)
			*timeout_ms = (int)due;
	}
	return rc;
}

elk_result_t
elk_stop_endpoint(elk_t* ctx, const char* name)
{
	LOCK(ctx);
	api_endpoint_t* endpoint = find_endpoint_named(ctx, name);

	if (!endpoint)
		return fail(ctx, ELK_ERR_INVALID, "no endpoint named '%s'", name ? name : "");
	endpoint_stop(&endpoint->endpoint);
	return ELK_OK;
}

void
elk_stop(elk_t* ctx)
{
	ctx->stopped = true;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] &&
		    ctx->endpoints[i]->in_use)
			endpoint_stop(&ctx->endpoints[i]->endpoint);
	}
}

static elk_t* volatile* g_stop_slot;

static inline void
stop_from_signal(void)
{
	elk_t* ctx = g_stop_slot ? *g_stop_slot : NULL;

	if (ctx)
		elk_stop(ctx);
}

void
elk_stop_on_signals(elk_t* volatile* slot)
{
	g_stop_slot = slot;
	os_console_on_stop(stop_from_signal);
}

static int
step_context(elk_t* ctx, int max_wait_ms)
{
	endpoint_t*	endpoints[ELK_MAX_ENDPOINTS] = { NULL };
	u32		live = 0;
	u64		now;
	int		rc;
	bool		waited = false;
	LOCK(ctx);

	/* A stop ends the run under way, not the context: reported once, a later step serves again. */
	if (atomic_exchange(&ctx->stopped, 0))
		return STEP_DONE;
	/* Devices belong to the frame loop: no frame waits longer than this, served or not. */
	if (ctx->device_count &&
	    (max_wait_ms < 0 || max_wait_ms > ELK_FRAME_MS))
		max_wait_ms = ELK_FRAME_MS;
	now = os_now_ms();
	if (ctx->tui.interval_ms)
	{
		u32 due = tui_wait_ms(&ctx->tui, now);

		if (max_wait_ms < 0 ||
		    (u32)max_wait_ms > due)
			max_wait_ms = due > 60000 ? 60000 : (int)due;
	}
	for (u32 i = 0; i < ctx->device_count; i++)
		device_tick(ctx->devices[i], now);
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] &&
		    ctx->endpoints[i]->in_use)
		{
			endpoints[i] = &ctx->endpoints[i]->endpoint;
			live++;
		}
	}
	/* Endpoints record what they wait for; with none, devices and remotes keep the loop alive. */
	rc = endpoint_group_gather(endpoints, ELK_MAX_ENDPOINTS, &ctx->group, max_wait_ms);
	if (!live &&
	    (ctx->device_count || ctx->remotes.count))
		rc = STEP_CONTINUE;
	if (rc == STEP_CONTINUE)
	{
		/* With devices only the table is empty and the frame is slept out, the lock free too. */
		if (!frame_wait(ctx, max_wait_ms, &waited))
			rc = STEP_ERROR;
		else if (waited &&
			 live)
			rc = endpoint_group_replay(endpoints, ELK_MAX_ENDPOINTS, &ctx->group);
	}
	/* The TUI ticks the devices it draws: at the time after the wait and the requests, since
	 * a request may have ticked them later than the frame's start (no tick goes backwards). */
	tui_update(&ctx->tui, ctx->devices, ctx->device_count, os_now_ms());
	return rc;
}

elk_result_t
elk_step(elk_t* ctx, int max_wait_ms)
{
	switch (step_context(ctx, max_wait_ms))
	{
	case STEP_CONTINUE: {
		return ELK_OK;
	} break;
	case STEP_DONE: {
		return ELK_STOPPED;
	} break;
	case STEP_ERROR: {
		return ELK_ERR_IO;
	} break;
	default: {
		INVALID_CODE_PATH;
	} break;
	}
	return ELK_ERR_IO;
}

elk_result_t
elk_run(elk_t* ctx)
{
	int rc;
	bool any = false;

	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
		any = any || (ctx->endpoints[i] && ctx->endpoints[i]->in_use);
	if (!any)
		LOG_WARN(ctx->remotes.count ? "no endpoint to run; the devices are simulated and the remotes served" :
					      "no endpoint to run; the devices are only simulated");
	/* One frame at a time: the lock is free between frames for other threads. */
	while ((rc = step_context(ctx, ELK_FRAME_MS)) == STEP_CONTINUE)
		;
	LOCK(ctx);
	/* The endpoints may have ended the run before a step saw the stop: it is used up either way. */
	ctx->stopped = 0;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] &&
		    ctx->endpoints[i]->in_use)
			endpoint_close(&ctx->endpoints[i]->endpoint);
	}
	tui_close(&ctx->tui);
	return rc == STEP_ERROR ? ELK_ERR_IO : ELK_STOPPED;
}

void
elk_remove_endpoint(elk_t* ctx, const char* name)
{
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint)
		return;
	endpoint_close(&endpoint->endpoint);
	endpoint->in_use = false;
}

/** @brief The log sink is process-wide, like util/log itself. */
static struct
{
	elk_log_fn	fn;
	void*		user;
} g_log_sink;

static inline void
log_trampoline(void* ctx, log_level_t level, const char* message)
{
	(void)ctx;
	g_log_sink.fn(g_log_sink.user, (elk_log_level_t)level, message);
}

void
elk_set_log_sink(elk_log_fn fn, void* user)
{
	g_log_sink.fn   = fn;
	g_log_sink.user = user;
	log_set_sink(fn ? log_trampoline : NULL, NULL);
}

void
elk_set_log_level(elk_log_level_t level)
{
	log_set_level((log_level_t)level);
}

void
elk_set_log_format(elk_log_format_t format)
{
	log_set_format((log_format_t)format);
}

elk_result_t
elk_set_tui(elk_t* ctx, uint32_t interval_ms)
{
	LOCK(ctx);
	if (!ctx ||
	    (interval_ms != 0 && (interval_ms < 10 || interval_ms > 60000)))
		return fail(ctx, ELK_ERR_INVALID, "the terminal UI interval must be 0 or 10 to 60000 milliseconds");
	if (!interval_ms)
	{
		tui_close(&ctx->tui);
		return ELK_OK;
	}
	if (!tui_open(&ctx->tui, ctx->arena, interval_ms))
		return fail(ctx, ELK_ERR_NOMEM, "out of memory opening the terminal UI");
	return ELK_OK;
}
