/**
 * @file
 * @brief Public C API: endpoint options, creation, checks, hooks and metrics.
 */
#include "api/elk_internal.h"

/** @brief Copies src into dst; NULL stays NULL and a too-long string fails with *ok = false. */
static const char*
copy_string(elk_t* ctx, char* dst, size_t cap, const char* src, const char* what, bool* ok)
{
	if (!src)
		return NULL;
	if (strlen(src) >= cap)
	{
		fail(ctx, ELK_ERR_INVALID, "%s is too long (max %zu bytes)", what, cap - 1);
		*ok = false;
		return NULL;
	}
	strcpy(dst, src);
	return dst;
}

/**
 * @brief The validation shared by create and elk_endpoint_check(): fails for no devices, a
 *        missing path or fd, a bad serial line, over-long strings and unusable TLS files.
 *
 * `o` borrows its strings; they are copied into `st`, so the caller's storage may go away, and
 * `o` is repointed at the copies. Opens nothing.
 */
static elk_result_t
validate_options(elk_t* ctx, endpoint_options_t* o, struct strings_t* st, device_t** devices, u32* count)
{
	bool ok = true;

	*count = 0;
	if (!o->id ||
	    !o->id[0])
		return fail(ctx, ELK_ERR_INVALID,
			    "the endpoint has no id; set options.id (or use (endpoint \"ID\" ...))");
	for (u32 i = 0; i < ctx->device_count; i++)
	{
		if (device_bound_to(ctx->devices[i], o->id))
			devices[(*count)++] = ctx->devices[i];
	}
	if (ctx->device_count == 0)
		return fail(ctx, ELK_ERR_INVALID, "the context has no devices to serve");
	if (*count == 0)
		return fail(ctx, ELK_ERR_INVALID,
			    "no device is assigned to endpoint '%s'; see elk_device_add_endpoint()", o->id);
	for (u32 i = 0; i < *count; i++)
	{
		const device_t*	same = device_find_unit_conflict(devices, i, devices[i]);
		const device_t*	any  = devices[i]->any_unit ?
			device_find_any_unit_clash(devices, i, devices[i]) : NULL;

		if (same)
			return fail(ctx, ELK_ERR_INVALID,
				    "unit id %u is used by devices '%s' and '%s' of the same endpoint; "
				    "assign them to different endpoints with elk_device_add_endpoint()",
				    devices[i]->unit_id, same->name, devices[i]->name);
		if (any)
			return fail(ctx, ELK_ERR_INVALID,
				    "devices '%s' and '%s' of the same endpoint both answer every unit id",
				    any->name, devices[i]->name);
		u32	lag = device_find_lag_without_target(devices[i], 0);

		if (lag != DEVICE_MAX_POINTS)
			return fail(ctx, ELK_ERR_INVALID,
				    "device '%s': %s %u: lag target %s %u is not the first address of a configured point",
				    devices[i]->name, space_name(devices[i]->points[lag].space),
				    devices[i]->points[lag].address,
				    space_name((space_kind_t)devices[i]->points[lag].model.target_space),
				    devices[i]->points[lag].model.target_address);
		if (!transport_unit_ok(o->transport, devices[i]->unit_id))
			return fail(ctx, ELK_ERR_INVALID,
				    "device '%s': unit id %u is not valid for %s (allowed: 1-247; 0 is broadcast, 248-255 reserved)",
				    devices[i]->name, devices[i]->unit_id, elk_transport_name(o->transport));
	}
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS; i++)
	{
		const api_endpoint_t*	other = ctx->endpoints[i];

		if (!other ||
		    !other->in_use)
			continue;
		if (strcmp(other->strings.id, o->id) == 0)
			return fail(ctx, ELK_ERR_INVALID, "an endpoint with id '%s' already exists", o->id);
		if (transport_is(o->transport, TRANSPORT_SERIAL) &&
		    transport_is(other->options.transport, TRANSPORT_SERIAL) &&
		    o->path &&
		    strcmp(other->strings.path, o->path) == 0)
			return fail(ctx, ELK_ERR_INVALID, "endpoints '%s' and '%s' both use the serial device %s",
				    other->strings.id, o->id, o->path);
	}
	if (!name_ok(o->id, ENDPOINT_ID_MAX))
		return fail(ctx, ELK_ERR_INVALID, "the endpoint id must be 1 to %d lowercase letters, digits or '-'",
			    ENDPOINT_ID_MAX - 1);
	o->id = copy_string(ctx, st->id, sizeof(st->id), o->id, "endpoint id", &ok);
	if (transport_is(o->transport, TRANSPORT_SERIAL) &&
	    (!o->path || !o->path[0]))
	{
		return fail(ctx, ELK_ERR_INVALID, "this mode needs a device path");
	}
	if (transport_is(o->transport, TRANSPORT_FD) && o->fd < 0)
	{
		return fail(ctx, ELK_ERR_INVALID, "this mode needs an open fd");
	}
	if (o->char_timing &&
	    !(transport_is(o->transport, TRANSPORT_RTU) && transport_is(o->transport, TRANSPORT_STREAM)))
		return fail(ctx, ELK_ERR_INVALID, "char_timing is only valid in the RTU serial modes");
	if (o->char_timing &&
	    o->baud == 0 &&
	    o->transport != ELK_TRANSPORT_RTU_DEVICE)
		return fail(ctx, ELK_ERR_INVALID, "char_timing needs a baud rate");
	if (o->rs485.mode != RS485_OFF &&
	    (o->transport != ELK_TRANSPORT_RTU_DEVICE &&
	     o->transport != ELK_TRANSPORT_ASCII_DEVICE))
		return fail(ctx, ELK_ERR_INVALID, "rs485 is only valid in the rtu-device and ascii-device modes");
	if (!os_rs485_valid(&o->rs485))
		return fail(ctx, ELK_ERR_INVALID, "invalid RS-485 settings (rs485 off, kernel or rts, RTS delays 0 to 100000 microseconds, set_rts only with rts)");
	if ((o->data_bits != 7 && o->data_bits != 8) ||
	    (o->stop_bits != 1 && o->stop_bits != 2) ||
	    (unsigned)o->parity > PARITY_SPACE)
	{
		return fail(ctx, ELK_ERR_INVALID,
			    "serial line needs 7 or 8 data bits, 1 or 2 stop bits and a valid parity");
	}

	o->address = copy_string(ctx, st->bind, sizeof(st->bind), o->address, "address", &ok);
	o->http_address = copy_string(ctx, st->http_bind, sizeof(st->http_bind), o->http_address,
				      "HTTP address", &ok);
	/* Names are resolved here so a typo fails with its own message; the transport resolves again to bind. */
	for (u32 i = 0; i < 2 && ok; i++)
	{
		const char*	host = i == 0 ? o->address : o->http_address;
		os_addr_t	addr;

		if (host &&
		    i == 0 &&
		    transport_is(o->transport, TRANSPORT_STREAM))
			continue;
		if (host &&
		    !os_ip_is_literal(host) &&
		    (!os_host_name_valid(host) ||
		     os_resolve(host, 0, false, &addr, 1) == 0))
		{
			return fail(ctx, ELK_ERR_INVALID, "%saddress '%s' is not an IP address and does not resolve to one",
				    i == 0 ? "" : "HTTP ", host);
		}
	}
	if (o->http_allowed_hosts && !net_obs_hosts_valid(o->http_allowed_hosts))
	{
		return fail(ctx, ELK_ERR_INVALID, "HTTP allowed hosts must be at most %d comma-separated host names "
			    "of letters, digits, '.', '-' and '_' (%d characters in all)",
			    NET_OBS_HOSTS_COUNT, NET_OBS_HOSTS_MAX - 1);
	}
	o->http_allowed_hosts = copy_string(ctx, st->http_hosts, sizeof(st->http_hosts), o->http_allowed_hosts,
					    "HTTP allowed hosts", &ok);
	o->path         = copy_string(ctx, st->path, sizeof(st->path), o->path, "device path", &ok);
	o->tls.certificate = copy_string(ctx, st->certificate, sizeof(st->certificate), o->tls.certificate,
					 "TLS certificate path", &ok);
	o->tls.private_key = copy_string(ctx, st->private_key, sizeof(st->private_key), o->tls.private_key,
					 "TLS private key path", &ok);
	o->tls.ca_certificate = copy_string(ctx, st->ca_certificate, sizeof(st->ca_certificate),
					    o->tls.ca_certificate, "TLS CA path", &ok);
	o->tls.tls1_2_ciphers = copy_string(ctx, st->tls1_2_ciphers, sizeof(st->tls1_2_ciphers),
					    o->tls.tls1_2_ciphers, "TLS 1.2 cipher list", &ok);
	o->tls.tls1_3_ciphersuites = copy_string(ctx, st->tls1_3_ciphersuites, sizeof(st->tls1_3_ciphersuites),
						 o->tls.tls1_3_ciphersuites, "TLS 1.3 ciphersuites", &ok);
	if (!ok)
		return ELK_ERR_INVALID;
	if (o->tls_enabled)
	{
		net_tls_ctx_t	tls;

		if (!endpoint_check_tls(o, &tls))
			return fail(ctx, ELK_ERR_LISTEN, "%s", tls.error);
	}
	return ELK_OK;
}

/** @brief A string option as the public struct shows it: NULL when unset or empty. */
static inline const char*
nonempty(const char* text)
{
	return text && text[0] ? text : NULL;
}

/** @brief Internal endpoint options as the public struct (strings borrowed from @p o). */
static elk_endpoint_options_t
options_to_public(const endpoint_options_t* o)
{
	return (elk_endpoint_options_t){
		.id                             = o->id,
		.transport                           = o->transport,
		.address                = o->address,
		.port                           = o->port,
		.http_address              = o->http_address,
		.http_port                      = o->http_port,
		.http_control                   = o->http_control,
		.http_ui                        = o->http_ui,
		.http_allowed_hosts             = o->http_allowed_hosts,
		.path                           = nonempty(o->path),
		.fd                             = 0,
		.seed                           = o->seed,
		.idle_timeout_ms                = o->idle_timeout_ms,
		.frame_gap_ms                   = o->frame_gap_ms,
		.baud                           = o->baud,
		.strict_t15                     = o->strict_t15,
		.char_timing                    = o->char_timing,
		.broadcast_execute              = o->broadcast_execute,
		.data_bits                      = o->data_bits,
		.parity                         = (elk_parity_t)o->parity,
		.stop_bits                      = o->stop_bits,
		.rs485                          = rs485_to_public(&o->rs485),
		.tls_enabled                    = o->tls_enabled,
		.tls_handshake_timeout_ms       = o->tls_handshake_timeout_ms,
		.tls_certificate                = nonempty(o->tls.certificate),
		.tls_private_key                = nonempty(o->tls.private_key),
		.tls_ca_certificate             = o->tls.ca_certificate,
		.tls_optional_client_certificate = !o->tls.require_client_certificate,
		.tls_min_version                = (elk_tls_version_t)o->tls.min_version,
		.tls_ciphers_1_2                = o->tls.tls1_2_ciphers,
		.tls_ciphersuites_1_3           = o->tls.tls1_3_ciphersuites,
	};
}

/* The state of every endpoint of the context, for the metrics and the control API of any of them. */
static u32
wait_endpoints(void* host, net_endpoint_stat_t* out, u32 cap, u64 now_ms)
{
	const elk_t*	ctx = host;
	u32		n   = 0;

	for (u32 i = 0; i < ELK_MAX_ENDPOINTS && n < cap; i++)
	{
		api_endpoint_t*	e = ctx->endpoints[i];
		elk_state_t	state;

		if (!e ||
		    !e->in_use)
			continue;
		out[n] = (net_endpoint_stat_t){ .since_ms = 0 };
		state  = endpoint_health(&e->endpoint, now_ms, out[n].detail, sizeof(out[n].detail));
		snprintf(out[n].name, sizeof(out[n].name), "%s", e->strings.id);
		snprintf(out[n].state, sizeof(out[n].state), "%s", elk_state_name(state));
		out[n].since_ms = now_ms - e->endpoint.health.since_ms;
		out[n].changes  = e->endpoint.health.changes;
		n++;
	}
	return n;
}

static u32	frame_trampoline(void* user, net_frame_dir_t dir, const char* peer, u8* data, u32 len, u32 capacity);
static void	conn_trampoline(void* user, u64 id, const char* peer, net_close_reason_t reason);

/* What the context adds to an endpoint once endpoint_init() opened it (which clears the struct). */
static void
wire_endpoint(elk_t* ctx, api_endpoint_t* s)
{
	s->endpoint.obs.lock                = &ctx->lock;
	s->endpoint.obs.wait_hook           = remote_hub_wait_hook(&ctx->remotes);
	s->endpoint.obs.wait_hook.host      = ctx;
	s->endpoint.obs.wait_hook.endpoints = wait_endpoints;
	s->endpoint.obs.frame_fn            = s->frame_fn ? frame_trampoline : NULL;
	s->endpoint.obs.frame_user          = s;
	s->endpoint.obs.conn_fn             = s->conn_fn ? conn_trampoline : NULL;
	s->endpoint.obs.conn_user           = s;
}

/** @brief Common tail of both create functions; the failure message is left in the context. */
static elk_result_t
create_endpoint(elk_t* ctx, endpoint_options_t o, api_endpoint_t** out)
{
	api_endpoint_t*	s     = NULL;
	elk_result_t		error = ELK_OK;
	elk_result_t		rc    = ELK_OK;

	*out = NULL;
	for (u32 i = 0; i < ELK_MAX_ENDPOINTS && !s; i++)
	{
		if (!ctx->endpoints[i])
			ctx->endpoints[i] = ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, api_endpoint_t, 1, 16);
		if (ctx->endpoints[i] && !ctx->endpoints[i]->in_use)
			s = ctx->endpoints[i];
		else if (!ctx->endpoints[i])
			return fail(ctx, ELK_ERR_NOMEM, "out of memory while creating an endpoint");
	}
	if (!s)
		return fail(ctx, ELK_ERR_INVALID, "too many endpoints (max %d per context)", ELK_MAX_ENDPOINTS);

	error = validate_options(ctx, &o, &s->strings, s->devices, &s->device_count);
	if (error != ELK_OK)
	{
		/* An endpoint that fails on TLS has always logged it; keep that for log readers. */
		if (error == ELK_ERR_LISTEN)
			LOG_WARN("cannot configure TLS: %s", ctx->error);
		return error;
	}

	o.devices      = s->devices;
	o.device_count = s->device_count;
	o.health_sink  = &ctx->health_sink;
	rc = endpoint_init(&s->endpoint, &o);
	switch (rc)
	{
	case ELK_OK: { } break;
	case ELK_ERR_SERIAL:
	{
		return fail(ctx, rc, o.rs485.mode == RS485_RTS ?
			    "cannot open the serial device, or RS-485 RTS control was refused (see the log)" :
			    o.rs485.mode != RS485_OFF ?
			    "cannot open the serial device, or its driver refused RS-485 mode (see the log)" :
			    "cannot open the serial device or PTY");
	} break;
	case ELK_ERR_LISTEN:
	{
		return fail(ctx, rc, "cannot listen on %s:%u (address in use, invalid, or TLS setup failed)",
			    o.address ? o.address : "", o.port);
	} break;
	default: { return fail(ctx, rc, "cannot start the %s endpoint", elk_transport_name(o.transport)); } break;
	}
	/* A port 0 request now holds the port the OS picked. */
	if (endpoint_port(&s->endpoint) != 0)
		o.port = endpoint_port(&s->endpoint);
	if (endpoint_http_port(&s->endpoint) != 0)
		o.http_port = endpoint_http_port(&s->endpoint);
	s->ctx        = ctx;
	s->options    = o;
	s->in_use     = true;
	s->frame_fn   = NULL;
	s->frame_user = NULL;
	s->conn_fn    = NULL;
	s->conn_user  = NULL;
	wire_endpoint(ctx, s);
	*out = s;
	return ELK_OK;
}

elk_result_t
elk_endpoint_restart(elk_t* ctx, const char* name, const elk_restart_options_t* options)
{
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);
	endpoint_t*	e;
	endpoint_options_t o;
	net_link_t	link;
	health_track_t	health;
	__typeof__(endpoint->endpoint.obs.metrics) metrics;
	elk_result_t	rc;
	bool		reset = options && options->reset;

	if (!endpoint ||
	    !endpoint->in_use)
		return fail(ctx, ELK_ERR_INVALID, "an endpoint is required");
	e = &endpoint->endpoint;
	endpoint_close(e);
	endpoint_health(e, os_now_ms(), NULL, 0);	/* the stop is a change the hook hears */
	link    = e->obs.link;
	metrics = e->obs.metrics;
	health  = e->health;
	o              = endpoint->options;
	o.faults       = NULL;			/* the ones set since then are in `link` */
	o.health_sink  = NULL;			/* the track is put back below, then the change is noted */
	rc = endpoint_init(e, &o);
	if (reset)
	{
		for (u32 k = 0; k < NET_LINK_KINDS; k++)
			link.fired[k] = 0;
		link.restart.failures = 0;
		memset(&metrics, 0, sizeof(metrics));
		health = (health_track_t){ 0 };
	}
	link.restart.down = false;
	e->obs.link       = link;
	metrics.connections_active = 0;
	e->obs.metrics    = metrics;
	health.kind       = ELK_OBJECT_ENDPOINT;
	health.name       = e->id;
	health.sink       = &ctx->health_sink;
	e->health         = health;
	wire_endpoint(ctx, endpoint);
	if (rc != ELK_OK)
		return fail(ctx, rc, "cannot reopen the %s endpoint; it stays closed, restart it again or remove it",
			    elk_transport_name(o.transport));
	endpoint_health(e, os_now_ms(), NULL, 0);
	return ELK_OK;
}

/** @brief Public options to internal ones; false and a failure in ctx for an enum out of range. */
static bool
options_from_public(elk_t* ctx, const elk_endpoint_options_t* in, endpoint_options_t* o)
{
	if (!in ||
	    (unsigned)in->transport >= TRANSPORT_COUNT ||
	    (unsigned)in->parity > ELK_PARITY_SPACE ||
	    (unsigned)in->rs485.mode > ELK_RS485_RTS ||
	    (unsigned)in->tls_min_version > ELK_TLS_1_3)
	{
		fail(ctx, ELK_ERR_INVALID, "invalid mode, parity, RS-485 mode or TLS version");
		return false;
	}
	*o = (endpoint_options_t){
		.id                       = in->id,
		.transport                     = in->transport,
		.address          = in->address ? in->address : "127.0.0.1",
		.http_address        = in->http_address,
		.http_port                = in->http_any_port ? 0 : in->http_port ? in->http_port : ENDPOINT_DEFAULT_HTTP_PORT,
		.http_control             = in->http_control,
		.http_ui                  = in->http_ui,
		.http_allowed_hosts       = in->http_allowed_hosts,
		.port                     = in->any_port ? 0 : in->port ? in->port : ENDPOINT_DEFAULT_PORT,
		.path                     = in->path,
		.fd                       = in->fd,
		.seed                     = in->seed,
		.idle_timeout_ms          = in->idle_timeout_ms,
		.frame_gap_ms             = in->frame_gap_ms,
		.baud                     = in->baud,
		.strict_t15               = in->strict_t15,
		.char_timing              = in->char_timing,
		.broadcast_execute        = in->broadcast_execute,
		.data_bits                = in->data_bits ? in->data_bits : 8,
		.parity                   = (parity_t)in->parity,
		.stop_bits                = in->stop_bits ? in->stop_bits : 1,
		.rs485                    = rs485_from_public(&in->rs485),
		.tls_enabled              = in->tls_enabled,
		.tls_handshake_timeout_ms = in->tls_handshake_timeout_ms ? in->tls_handshake_timeout_ms :
					    ENDPOINT_DEFAULT_TLS_HANDSHAKE_TIMEOUT_MS,
		.tls = {
			.certificate                = in->tls_certificate,
			.private_key                = in->tls_private_key,
			.ca_certificate             = in->tls_ca_certificate,
			.require_client_certificate = !in->tls_optional_client_certificate,
			.min_version                = in->tls_min_version,
			.tls1_2_ciphers             = in->tls_ciphers_1_2,
			.tls1_3_ciphersuites        = in->tls_ciphersuites_1_3,
		},
	};
	return true;
}

/** @brief Adds the entry name to the error a failed call left in the context. */
elk_result_t
entry_fail(elk_t* ctx, elk_result_t code, const char* where)
{
	char	detail[sizeof(ctx->error)];

	snprintf(detail, sizeof(detail), "%s", ctx->error[0] ? ctx->error : "failed");
	return fail(ctx, code, "%s: %s", where, detail);
}

elk_result_t
elk_endpoint_create(elk_t* ctx, const elk_endpoint_options_t* in)
{
	endpoint_options_t	o;
	api_endpoint_t*		created = NULL;
	elk_result_t		result;
	LOCK(ctx);

	if (!options_from_public(ctx, in, &o))
		return ELK_ERR_INVALID;
	result = create_endpoint(ctx, o, &created);
	if (result != ELK_OK ||
	    !in->faults)
		return result;
	for (u32 kind = 0; kind < ELK_FAULT_KIND_COUNT; kind++)
	{
		char	where[32];

		if (!in->faults[kind])
			continue;
		snprintf(where, sizeof(where), "faults[%s]", FAULT_KIND_NAMES[kind]);
		result = elk_endpoint_set_fault(ctx, created->strings.id, (elk_fault_kind_t)kind, in->faults[kind]);
		if (result != ELK_OK)
		{
			elk_remove_endpoint(ctx, created->strings.id);
			return entry_fail(ctx, result, where);
		}
	}
	return ELK_OK;
}

elk_result_t
elk_endpoint_check(elk_t* ctx, const elk_endpoint_options_t* in)
{
	endpoint_options_t	o;
	struct strings_t	strings;
	device_t*		devices[ENDPOINT_MAX_DEVICES];
	u32			count;
	elk_result_t		result;
	LOCK(ctx);

	if (!options_from_public(ctx, in, &o))
		return ELK_ERR_INVALID;
	result = validate_options(ctx, &o, &strings, devices, &count);
	if (result != ELK_OK ||
	    !in->faults)
		return result;
	for (u32 kind = 0; kind < ELK_FAULT_KIND_COUNT; kind++)
	{
		fault_t	fault;
		char	where[32];

		if (!in->faults[kind])
			continue;
		result = endpoint_fault_from_public(ctx, o.transport, (elk_fault_kind_t)kind, in->faults[kind], &fault);
		if (result != ELK_OK)
		{
			snprintf(where, sizeof(where), "faults[%s]", FAULT_KIND_NAMES[kind]);
			return entry_fail(ctx, result, where);
		}
	}
	return ELK_OK;
}

#if WITH_CONFIG
size_t
elk_config_endpoint_count(const elk_t* ctx)
{
	LOCK(ctx);
	return ctx->has_config ? ctx->config.endpoint_count : 0;
}

elk_result_t
elk_endpoint_create_from_config_at(elk_t* ctx, size_t index)
{
	endpoint_options_t	o;
	api_endpoint_t*		created = NULL;
	LOCK(ctx);

	if (!ctx->has_config)
		return fail(ctx, ELK_ERR_INVALID, "no config loaded; call elk_load_config first");
	if (index >= ctx->config.endpoint_count)
		return fail(ctx, ELK_ERR_INVALID, "the config has %u endpoint%s, no endpoint %zu",
			    ctx->config.endpoint_count, ctx->config.endpoint_count == 1 ? "" : "s", index);
	if (!options_from_public(ctx, &ctx->config.endpoints[index].options, &o))
		return ELK_ERR_INVALID;
	o.faults = &ctx->config.endpoints[index].faults;
	return create_endpoint(ctx, o, &created);
}

elk_result_t
elk_endpoint_create_from_config(elk_t* ctx)
{
	LOCK(ctx);
	return elk_endpoint_create_from_config_at(ctx, 0);
}

elk_result_t
elk_config_endpoint_options_at(elk_t* ctx, size_t index, elk_endpoint_options_t* out)
{
	LOCK(ctx);

	if (!ctx->has_config)
		return fail(ctx, ELK_ERR_INVALID, "no config loaded; call elk_load_config first");
	if (index >= ctx->config.endpoint_count)
		return fail(ctx, ELK_ERR_INVALID, "the config has %u endpoint%s, no endpoint %zu",
			    ctx->config.endpoint_count, ctx->config.endpoint_count == 1 ? "" : "s", index);
	*out = ctx->config.endpoints[index].options;
	return ELK_OK;
}

bool
elk_config_endpoint_fault(elk_t* ctx, size_t index, elk_fault_kind_t kind, elk_fault_t* out)
{
	const fault_set_t*	set;
	const fault_t*		fault;
	LOCK(ctx);

	if (!ctx ||
	    !ctx->has_config ||
	    index >= ctx->config.endpoint_count ||
	    (unsigned)kind >= FAULT_KIND_COUNT ||
	    !out)
		return false;
	set = &ctx->config.endpoints[index].faults;
	if ((set->present & FAULT_BIT(kind)) == 0)
		return false;
	fault = &set->by_kind[kind];
	*out = (elk_fault_t){
		.percent        = fault->schedule_count ? 0 : fault->percent,
		.delay_ms       = fault->delay_ms,
		.mode           = ELK_CORRUPT_PDU,
		.schedule_count = fault->schedule_count,
	};
	for (u32 i = 0; i < fault->schedule_count; i++)
	{
		out->schedule[i].after_ms = fault->schedule[i].after_ms;
		out->schedule[i].count    = fault->schedule[i].count;
	}
	return true;
}

elk_result_t
elk_config_endpoint_options(elk_t* ctx, elk_endpoint_options_t* out)
{
	LOCK(ctx);
	return elk_config_endpoint_options_at(ctx, 0, out);
}
#else
size_t
elk_config_endpoint_count(const elk_t* ctx)
{
	LOCK(ctx);
	(void)ctx;
	return 0;
}

elk_result_t
elk_endpoint_create_from_config_at(elk_t* ctx, size_t index)
{
	LOCK(ctx);
	(void)index;
	return fail(ctx, ELK_ERR_UNSUPPORTED, "built without config support");
}

elk_result_t
elk_endpoint_create_from_config(elk_t* ctx)
{
	LOCK(ctx);
	return elk_endpoint_create_from_config_at(ctx, 0);
}

elk_result_t
elk_config_endpoint_options_at(elk_t* ctx, size_t index, elk_endpoint_options_t* out)
{
	LOCK(ctx);
	(void)index;
	(void)out;
	return fail(ctx, ELK_ERR_UNSUPPORTED, "built without config support");
}

bool
elk_config_endpoint_fault(elk_t* ctx, size_t index, elk_fault_kind_t kind, elk_fault_t* out)
{
	LOCK(ctx);
	(void)index;
	(void)kind;
	(void)out;
	return false;
}

elk_result_t
elk_config_endpoint_options(elk_t* ctx, elk_endpoint_options_t* out)
{
	LOCK(ctx);
	return elk_config_endpoint_options_at(ctx, 0, out);
}
#endif

/** @brief Adapts the net-layer frame hook to the public one. */
static u32
frame_trampoline(void* user, net_frame_dir_t dir, const char* peer, u8* data, u32 len, u32 capacity)
{
	api_endpoint_t*	endpoint = user;
	elk_frame_t		frame  = {
		.direction = dir == NET_FRAME_SENT ? ELK_FRAME_SENT : ELK_FRAME_RECEIVED,
		.transport      = endpoint->endpoint.transport,
		.peer      = peer ? peer : "",
		.data      = data,
		.len       = len,
		.capacity  = capacity,
	};
	size_t			out    = endpoint->frame_fn(endpoint->frame_user, endpoint->ctx, endpoint->strings.id, &frame);

	return out > capacity ? capacity + 1 : (u32)out;
}

elk_result_t
elk_endpoint_set_frame_hook(elk_t* ctx, const char* name, elk_frame_fn fn, void* user)
{
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint)
		return fail(ctx, ELK_ERR_INVALID, "a running endpoint is required");
	endpoint->frame_fn          = fn;
	endpoint->frame_user        = user;
	endpoint->endpoint.obs.frame_fn   = fn ? frame_trampoline : NULL;
	endpoint->endpoint.obs.frame_user = endpoint;
	return ELK_OK;
}

/** @brief Adapts the net-layer connection hook to the public one. */
static void
conn_trampoline(void* user, u64 id, const char* peer, net_close_reason_t reason)
{
	api_endpoint_t*	endpoint = user;
	elk_connection_t	event  = {
		.connected = reason == NET_CLOSE_NONE,
		.id        = id,
		.transport      = endpoint->endpoint.transport,
		.peer      = peer,
		.reason    = (elk_close_reason_t)reason,
	};

	endpoint->conn_fn(endpoint->conn_user, endpoint->ctx, endpoint->strings.id, &event);
}

elk_result_t
elk_endpoint_set_connection_hook(elk_t* ctx, const char* name, elk_connection_fn fn, void* user)
{
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint)
		return fail(ctx, ELK_ERR_INVALID, "a running endpoint is required");
	endpoint->conn_fn              = fn;
	endpoint->conn_user            = user;
	endpoint->endpoint.obs.conn_fn   = fn ? conn_trampoline : NULL;
	endpoint->endpoint.obs.conn_user = endpoint;
	return ELK_OK;
}

const char*
elk_endpoint_pty_name(elk_t* ctx, const char* name)
{
	LOCK(ctx);
	api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	return endpoint ? endpoint_pty_name(&endpoint->endpoint) : NULL;
}

const char*
elk_endpoint_at(elk_t* ctx, size_t index)
{
	LOCK(ctx);
	for (u32 i = 0; ctx && i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] &&
		    ctx->endpoints[i]->in_use &&
		    index-- == 0)
			return ctx->endpoints[i]->strings.id;
	}
	return NULL;
}

elk_result_t
elk_endpoint_options(elk_t* ctx, const char* name, elk_endpoint_options_t* out)
{
	LOCK(ctx);
	const api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !out)
		return ELK_ERR_INVALID;
	*out = options_to_public(&endpoint->options);
	return ELK_OK;
}

size_t
elk_endpoint_metrics(elk_t* ctx, const char* name, char* out, size_t size)
{
	LOCK(ctx);
	const api_endpoint_t*	endpoint = find_endpoint_named(ctx, name);

	if (!endpoint ||
	    !out ||
	    size == 0)
		return 0;
	return net_obs_render_metrics(&endpoint->endpoint.obs, out, size > UINT32_MAX ? UINT32_MAX : (u32)size);
}

