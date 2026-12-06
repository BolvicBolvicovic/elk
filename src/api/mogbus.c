/**
 * @file
 * @brief Public C API (include/mogbus.h): a thin top layer over config (optional), device,
 *        server and util.
 *
 * Nothing else includes this module. Handles are structs pushed on the context arena, so the
 * API itself never calls malloc.
 */
#include "mogbus.h"
#include "api/remote.h"
#include "api/rs485_api.h"
#include "build_config.h"
#include "client/client.h"
#include "device/action.h"
#include "device/device.h"
#include "modbus/pdu.h"
#include "net/net_obs.h"
#include "net/rtu_framer.h"
#include "os/os_console.h"
#include "os/os_mutex.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "server/server.h"
#include "util/log.h"
#include "view/view.h"
#include "vlib/arena.h"
#include "vlib/macros.h"
#if WITH_CONFIG
#include "config/config.h"
#include "vlib/readfile.h"
#include "server/server_config.h"
#endif
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/** @brief The public enums are mapped by value, so they must match the internal ones. */
_Static_assert((int)VIEW_MAX_DEVICES == (int)SERVER_MAX_DEVICES, "view and context device limits differ");
_Static_assert(MOGBUS_MAX_POINTS == DEVICE_MAX_POINTS, "public and internal point limits differ");
_Static_assert((int)MOGBUS_CUSTOM_FAULT_MAX == (int)FAULT_MAX_CUSTOM &&
	       (int)MOGBUS_CUSTOM_FAULT_NAME_MAX == (int)FAULT_CUSTOM_NAME_MAX &&
	       (int)MOGBUS_CUSTOM_FAULT_MAX_FCS == (int)FAULT_MAX_FCS &&
	       (int)MOGBUS_FAULT_MAX_STEPS == (int)FAULT_MAX_SCHEDULE_STEPS &&
	       (int)MOGBUS_FAULT_TARGET_DEVICE == (int)FAULT_TARGET_DEVICE &&
	       (int)MOGBUS_FAULT_TARGET_POINT == (int)FAULT_TARGET_POINT &&
	       (int)MOGBUS_FAULT_TARGET_COUNT == (int)FAULT_TARGET_COUNT,
	       "public and internal custom fault limits and target kinds differ");
_Static_assert((int)MOGBUS_COIL == (int)SPACE_COIL &&
	       (int)MOGBUS_DISCRETE == (int)SPACE_DISCRETE &&
	       (int)MOGBUS_INPUT == (int)SPACE_INPUT &&
	       (int)MOGBUS_HOLDING == (int)SPACE_HOLDING &&
	       (int)MOGBUS_SPACE_COUNT == (int)SPACE_COUNT, "space enum");
_Static_assert((int)MOGBUS_TYPE_U16 == (int)VT_U16 && (int)MOGBUS_TYPE_S16 == (int)VT_S16 &&
	       (int)MOGBUS_TYPE_U32 == (int)VT_U32 && (int)MOGBUS_TYPE_S32 == (int)VT_S32 &&
	       (int)MOGBUS_TYPE_F32 == (int)VT_F32 && (int)MOGBUS_TYPE_BOOL == (int)VT_BOOL &&
	       (int)MOGBUS_TYPE_U64 == (int)VT_U64 && (int)MOGBUS_TYPE_S64 == (int)VT_S64 &&
	       (int)MOGBUS_TYPE_F64 == (int)VT_F64 && (int)MOGBUS_TYPE_STRING == (int)VT_STRING,
	       "value type enum");
_Static_assert((int)MOGBUS_BYTES_BIG == (int)BYTES_BIG &&
	       (int)MOGBUS_BYTES_LITTLE == (int)BYTES_LITTLE, "byte order enum");
_Static_assert((int)MOGBUS_WORDS_HIGH_FIRST == (int)WORDS_HIGH_FIRST &&
	       (int)MOGBUS_WORDS_LOW_FIRST == (int)WORDS_LOW_FIRST, "word order enum");
_Static_assert((int)MOGBUS_POINT_STATIC == (int)POINT_STATIC &&
	       (int)MOGBUS_POINT_RAMP == (int)POINT_RAMP, "point kind enum");
_Static_assert((int)MOGBUS_RAMP_WRAP == (int)RAMP_WRAP &&
	       (int)MOGBUS_RAMP_BOUNCE == (int)RAMP_BOUNCE &&
	       (int)MOGBUS_RAMP_HOLD == (int)RAMP_HOLD, "ramp mode enum");
_Static_assert((int)MOGBUS_PARITY_NONE == (int)PARITY_NONE &&
	       (int)MOGBUS_PARITY_EVEN == (int)PARITY_EVEN &&
	       (int)MOGBUS_PARITY_ODD == (int)PARITY_ODD &&
	       (int)MOGBUS_PARITY_MARK == (int)PARITY_MARK &&
	       (int)MOGBUS_PARITY_SPACE == (int)PARITY_SPACE, "parity enum");
_Static_assert((int)MOGBUS_LOG_DEBUG == (int)LOG_LEVEL_DEBUG &&
	       (int)MOGBUS_LOG_INFO == (int)LOG_LEVEL_INFO &&
	       (int)MOGBUS_LOG_WARN == (int)LOG_LEVEL_WARN &&
	       (int)MOGBUS_LOG_OFF == (int)LOG_LEVEL_OFF, "log level enum");
_Static_assert((int)MOGBUS_FAULT_DELAY == (int)FAULT_DELAY &&
	       (int)MOGBUS_FAULT_DROP == (int)FAULT_DROP &&
	       (int)MOGBUS_FAULT_EXCEPTION == (int)FAULT_EXCEPTION &&
	       (int)MOGBUS_FAULT_CORRUPT == (int)FAULT_CORRUPT &&
	       (int)MOGBUS_FAULT_DISCONNECT == (int)FAULT_DISCONNECT &&
	       (int)MOGBUS_FAULT_RESTART == (int)FAULT_RESTART &&
	       (int)MOGBUS_FAULT_SENSOR_DISCONNECT == (int)FAULT_SENSOR_DISCONNECT &&
	       (int)MOGBUS_FAULT_KIND_COUNT == (int)FAULT_KIND_COUNT, "fault kind enum");
_Static_assert((int)MOGBUS_MAX_DEVICES == (int)SERVER_MAX_DEVICES, "device limit");
_Static_assert(sizeof(((mogbus_device_info_t*)0)->custom_fcs) /
	       sizeof(((mogbus_device_info_t*)0)->custom_fcs[0]) == DEVICE_MAX_CUSTOM_FCS,
	       "custom function code limit");
_Static_assert((int)MOGBUS_LOG_TEXT == (int)LOG_FORMAT_TEXT &&
	       (int)MOGBUS_LOG_JSON == (int)LOG_FORMAT_JSON, "log format enum");

_Static_assert(MOGBUS_MAX_REMOTES == REMOTE_MAX, "remote limit");

#define VERSION_STRING_(a, b, c)	#a "." #b "." #c
#define VERSION_STRING(a, b, c)		VERSION_STRING_(a, b, c)

/**
 * @brief A server slot.
 *
 * Slots are reused after close because arena memory cannot be freed one by one. Strings of the
 * options are copied into `strings` (mogbus_server_check() validates into a stack copy of the
 * same struct).
 */
struct mogbus_server_t
{
	server_t	server;
	mogbus_t*	ctx;
	bool		in_use;
	device_t*	devices[SERVER_MAX_DEVICES];	/**< the devices this server serves, fixed at creation */
	u32		device_count;
	mogbus_frame_fn	frame_fn;	/**< frame hook of the host, or NULL */
	void*		frame_user;
	mogbus_connection_fn conn_fn;	/**< connection hook of the host, or NULL */
	void*		conn_user;
	server_options_t options;	/**< as created; its strings point into `strings` */
	/** @brief Copies of the option strings, so they outlive the caller's buffers. */
	struct strings_t
	{
		char	id[SERVER_ID_MAX];
		char	bind[SERVER_BIND_MAX];
		char	http_bind[SERVER_BIND_MAX];
		char	http_hosts[NET_OBS_HOSTS_MAX];
		char	path[SERVER_PATH_MAX];
		char	certificate[SERVER_TLS_PATH_MAX];
		char	private_key[SERVER_TLS_PATH_MAX];
		char	ca_certificate[SERVER_TLS_PATH_MAX];
		char	tls1_2_ciphers[SERVER_TLS_CIPHER_MAX];
		char	tls1_3_ciphersuites[SERVER_TLS_CIPHER_MAX];
	} strings;
};

/** @brief State of one context: its arena, the loaded config, devices and server slots. */
struct mogbus_t
{
	arena_t*	arena;
#if WITH_CONFIG
	config_t	config;		/**< last loaded file: server sections only are used */
	bool		has_config;
#endif
	net_poll_group_t group;		/**< scratch of the shared wait of mogbus_step() */
	view_t		view;		/**< live register view, open while a server asked for it */
	remote_hub_t	remotes;	/**< PLCs the context is the master of, see mogbus_context_add_remote() */
	device_t*	devices[SERVER_MAX_DEVICES];
	u32		device_count;
	mogbus_server_t* servers[MOGBUS_MAX_SERVERS];
	char		error[1024];	/**< message of the last failed call; empty if none */
	os_mutex_t	lock;		/**< recursive; held by every call that touches the context, released while a step waits */
};

/** @brief Locks a context (NULL is a no-op) and hands it back, for LOCK(). */
static inline mogbus_t*
lock_ctx(const mogbus_t* ctx)
{
	if (ctx)
		os_mutex_lock(&((mogbus_t*)ctx)->lock);
	return (mogbus_t*)ctx;
}

static inline void
unlock_ctx(mogbus_t** held)
{
	if (*held)
		os_mutex_unlock(&(*held)->lock);
}

/** @brief Holds the context lock until the end of the enclosing function, whatever way it returns. */
#define LOCK(ctx)	mogbus_t* lock_guard_ __attribute__((cleanup(unlock_ctx))) = lock_ctx(ctx)

/** @brief Records a failure message in the context and returns the code, so callers can `return fail(...)`. */
static mogbus_result_t __attribute__((format(printf, 3, 4)))
fail(mogbus_t* ctx, mogbus_result_t code, const char* fmt, ...)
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
mogbus_last_error(const mogbus_t* ctx)
{
	return ctx ? ctx->error : client_detached_error();
}

const char*
mogbus_version(void)
{
	return VERSION_STRING(MOGBUS_VERSION_MAJOR, MOGBUS_VERSION_MINOR, MOGBUS_VERSION_PATCH);
}

mogbus_result_t
mogbus_create(mogbus_t** out)
{
	arena_t*	arena = ARENA_ALLOC();
	mogbus_t*	ctx   = NULL;

	*out = NULL;
	if (arena)
		ctx = ARENA_PUSH_ARRAY_ALIGNED(arena, mogbus_t, 1, 16);
	if (!ctx)
	{
		if (arena)
			arena_release(arena);
		client_detached_errorf("out of memory mapping the context arena");
		return MOGBUS_ERR_NOMEM;
	}
	if (!os_mutex_init(&ctx->lock))
	{
		arena_release(arena);
		client_detached_errorf("cannot create the context lock");
		return MOGBUS_ERR_NOMEM;
	}
	ctx->arena      = arena;
	ctx->group.lock = &ctx->lock;
	remote_hub_init(&ctx->remotes);
	*out = ctx;
	return MOGBUS_OK;
}

void
mogbus_destroy(mogbus_t* ctx)
{
	if (!ctx)
		return;
	for (u32 i = 0; i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] && ctx->servers[i]->in_use)
			mogbus_server_close(ctx->servers[i]);
	}
	view_close(&ctx->view);
	remote_hub_close(&ctx->remotes);
	os_mutex_destroy(&ctx->lock);
	arena_release(ctx->arena);	/* the context lives in its own arena */
}

static inline device_t*
find_device(const mogbus_t* ctx, u8 unit)
{
	for (u32 i = 0; i < ctx->device_count; i++)
	{
		if (ctx->devices[i]->unit_id == unit)
			return ctx->devices[i];
	}
	return NULL;
}

/** @brief The first device that has the unit id of `dev` and shares a server with it, or NULL. */
static inline device_t*
device_conflict(const mogbus_t* ctx, const device_t* dev)
{
	for (u32 i = 0; i < ctx->device_count; i++)
	{
		if (ctx->devices[i] != dev &&
		    ctx->devices[i]->unit_id == dev->unit_id &&
		    device_shares_server(ctx->devices[i], dev))
			return ctx->devices[i];
	}
	return NULL;
}

/** @brief Text for people about where a remote is, e.g. "tcp 127.0.0.1:4242". */
static inline void
describe_endpoint(const mogbus_client_options_t* o, char* out, size_t size)
{
	const char* mode = mogbus_mode_name(o->mode);

	if (mode_is(o->mode, MODE_SERIAL))
		snprintf(out, size, "%s %s", mode, o->path ? o->path : "");
	else
		snprintf(out, size, "%s%s %s:%u", mode, o->tls_enabled ? "+tls" : "",
			 o->host ? o->host : "127.0.0.1", o->port);
}

#if WITH_CONFIG
/** @brief Opens the client of a (remote ...) of a config; false with the failure in ctx. */
static bool
open_config_remote(mogbus_t* ctx, const config_remote_t* r, client_t** out, char* endpoint, size_t size)
{
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c = NULL;

	o.mode            = r->mode;
	o.host            = r->host[0] ? r->host : "127.0.0.1";
	o.port            = r->port;
	o.path            = r->path;
	o.baud            = r->baud;
	o.data_bits       = r->data_bits;
	o.parity          = (mogbus_parity_t)r->parity;
	o.stop_bits       = r->stop_bits;
	o.rs485           = rs485_to_public(&r->rs485);
	o.timeout_ms      = r->timeout_ms;
	o.retries         = r->retries;
	o.byte_timeout_ms = r->byte_timeout_ms;
	o.tls_enabled     = r->tls;
	o.tls_ca_file     = r->tls_ca_file[0] ? r->tls_ca_file : NULL;
	o.tls_cert_file   = r->tls_cert_file[0] ? r->tls_cert_file : NULL;
	o.tls_key_file    = r->tls_key_file[0] ? r->tls_key_file : NULL;
	o.tls_server_name = r->tls_server_name[0] ? r->tls_server_name : NULL;
	o.tls_verify      = r->tls ? r->tls_verify : true;
	describe_endpoint(&o, endpoint, size);
	if (mogbus_client_open(&o, &c) != MOGBUS_OK)
	{
		fail(ctx, MOGBUS_ERR_CONFIG, "remote '%s': %s", r->name, mogbus_last_error(NULL));
		return false;
	}
	*out = c;
	return true;
}

mogbus_result_t
mogbus_load_config(mogbus_t* ctx, const char* path)
{
	arena_t*	scratch = ARENA_ALLOC();
	const char*	text;
	mogbus_result_t	result;
	LOCK(ctx);

	if (!scratch)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory allocating scratch arena");
	text = path ? readfile(scratch, path) : NULL;
	result = text ? mogbus_load_config_text(ctx, text) :
			fail(ctx, MOGBUS_ERR_CONFIG, "cannot read file '%s'", path ? path : "(null)");
	arena_release(scratch);
	return result;
}

mogbus_result_t
mogbus_load_config_text(mogbus_t* ctx, const char* text)
{
	config_t	loaded;
	arena_t*	scratch = ARENA_ALLOC();
	char		known[REMOTE_MAX][REMOTE_NAME_MAX];
	client_t*	clients[REMOTE_MAX] = { NULL };
	char		endpoints[REMOTE_MAX][96];
	u32		pos;
	mogbus_result_t	error   = MOGBUS_ERR_CONFIG;
	LOCK(ctx);

	pos = arena_pos(ctx->arena);
	if (!scratch)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory allocating scratch arena");
	for (u32 i = 0; i < ctx->remotes.count; i++)
		memcpy(known[i], ctx->remotes.remotes[i]->name, REMOTE_NAME_MAX);
	if (!text)
	{
		error = fail(ctx, MOGBUS_ERR_INVALID, "config text is required");
		goto done;
	}
	if (!config_load(ctx->arena, scratch, text, (const char (*)[REMOTE_NAME_MAX])known,
			 ctx->remotes.count, &loaded))
	{
		fail(ctx, MOGBUS_ERR_CONFIG, "%s", loaded.error);
		goto done;
	}
	if (ctx->device_count + loaded.device_count > SERVER_MAX_DEVICES)
	{
		fail(ctx, MOGBUS_ERR_CONFIG, "too many devices (max %d per context)", SERVER_MAX_DEVICES);
		goto done;
	}
	for (u32 i = 0; i < loaded.device_count; i++)
	{
		if (device_conflict(ctx, loaded.devices[i]))
		{
			fail(ctx, MOGBUS_ERR_CONFIG, "unit id %u is already used by another device",
			     loaded.devices[i]->unit_id);
			goto done;
		}
	}
	for (u32 i = 0; i < loaded.device_count; i++)
	{
		if (!loaded.devices[i]->any_unit)
			continue;
		for (u32 j = 0; j < ctx->device_count; j++)
		{
			if (!ctx->devices[j]->any_unit ||
			    !device_shares_server(ctx->devices[j], loaded.devices[i]))
				continue;
			fail(ctx, MOGBUS_ERR_CONFIG,
			     "devices '%s' and '%s' both set any-unit; only one device may answer every unit id",
			     ctx->devices[j]->name, loaded.devices[i]->name);
			goto done;
		}
	}
	for (u32 i = 0; i < loaded.remote_count; i++)
	{
		if (!open_config_remote(ctx, &loaded.remotes[i], &clients[i], endpoints[i], sizeof(endpoints[i])))
			goto done;
	}
	for (u32 i = 0; i < loaded.remote_count; i++)
	{
		const char* why = remote_hub_add(&ctx->remotes, ctx->arena, loaded.remotes[i].name, clients[i],
						 (u8)loaded.remotes[i].unit_id, endpoints[i]);

		if (why)
		{
			fail(ctx, MOGBUS_ERR_CONFIG, "remote '%s': %s", loaded.remotes[i].name, why);
			goto done;
		}
		clients[i] = NULL;
	}
	for (u32 i = 0; i < loaded.device_count; i++)
	{
		loaded.devices[i]->owner = ctx;
		loaded.devices[i]->remote_ops = &ctx->remotes.ops;
		ctx->devices[ctx->device_count++] = loaded.devices[i];
	}
	ctx->config     = loaded;
	ctx->has_config = true;
	error = MOGBUS_OK;

done:
	/* Give back what a rejected load took from the context arena. */
	if (error != MOGBUS_OK)
		arena_pop_to(ctx->arena, pos);
	for (u32 i = 0; i < REMOTE_MAX; i++)
		client_free(clients[i]);
	arena_release(scratch);
	return error;
}
#else
mogbus_result_t
mogbus_load_config(mogbus_t* ctx, const char* path)
{
	LOCK(ctx);
	(void)path;
	return fail(ctx, MOGBUS_ERR_UNSUPPORTED, "built without config support");
}

mogbus_result_t
mogbus_load_config_text(mogbus_t* ctx, const char* text)
{
	LOCK(ctx);
	(void)text;
	return fail(ctx, MOGBUS_ERR_UNSUPPORTED, "built without config support");
}
#endif

mogbus_result_t
mogbus_context_add_remote(mogbus_t* ctx, const char* name, const mogbus_client_options_t* options,
			  uint8_t unit_id)
{
	mogbus_client_t*	client = NULL;
	char			endpoint[96];
	const char*		text;
	bool			serial;
	LOCK(ctx);

	if (!name ||
	    !options)
		return fail(ctx, MOGBUS_ERR_INVALID, "a remote needs a name and client options");
	serial = mode_is(options->mode, MODE_SERIAL);
	if (!serial &&
	    options->host &&
	    !os_ip_is_literal(options->host))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "remote host '%s' must be an IP address (a name would be resolved while the servers wait)",
			    options->host);
	if (unit_id == 0 ||
	    (!mode_is(options->mode, MODE_MBAP) && unit_id > 247))
		return fail(ctx, MOGBUS_ERR_INVALID, "remote unit id %u is outside the valid range", unit_id);
	if (ctx->remotes.count >= REMOTE_MAX)
		return fail(ctx, MOGBUS_ERR_INVALID, "too many remotes (max %d per context)", MOGBUS_MAX_REMOTES);
	if (mogbus_client_open(options, &client) != MOGBUS_OK)
		return fail(ctx, MOGBUS_ERR_INVALID, "%s", mogbus_last_error(NULL));
	describe_endpoint(options, endpoint, sizeof(endpoint));
	text = remote_hub_add(&ctx->remotes, ctx->arena, name, client, unit_id, endpoint);
	if (text)
	{
		mogbus_client_close(client);
		return fail(ctx, MOGBUS_ERR_INVALID, "remote '%s': %s", name, text);
	}
	return MOGBUS_OK;
}

size_t
mogbus_remote_count(const mogbus_t* ctx)
{
	LOCK(ctx);
	return ctx->remotes.count;
}

static mogbus_result_t
fill_remote_info(const remote_t* r, mogbus_remote_info_t* out)
{
	u64 now = os_now_ms();

	memset(out, 0, sizeof(*out));
	snprintf(out->name, sizeof(out->name), "%s", r->name);
	snprintf(out->endpoint, sizeof(out->endpoint), "%s", r->endpoint);
	out->unit_id     = r->unit;
	out->ok          = r->ok;
	out->has_replied = r->ever;
	out->age_ms      = r->ever && now > r->last_ok_ms ? now - r->last_ok_ms : 0;
	out->sent        = r->sent;
	out->replied     = r->replied;
	out->failed      = r->failed;
	out->dropped     = r->dropped;
	out->queued      = r->count;
	snprintf(out->last_error, sizeof(out->last_error), "%s", r->error);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_remote_info_at(const mogbus_t* ctx, size_t index, mogbus_remote_info_t* out)
{
	LOCK(ctx);

	if (!ctx ||
	    !out ||
	    index >= ctx->remotes.count)
		return MOGBUS_ERR_INVALID;
	return fill_remote_info(ctx->remotes.remotes[index], out);
}

mogbus_result_t
mogbus_remote_info(const mogbus_t* ctx, const char* name, mogbus_remote_info_t* out)
{
	u32 index;
	LOCK(ctx);

	if (!ctx ||
	    !name ||
	    !out)
		return MOGBUS_ERR_INVALID;
	index = remote_hub_find(&ctx->remotes, name);
	if (index == REMOTE_MAX)
		return MOGBUS_ERR_INVALID;
	return fill_remote_info(ctx->remotes.remotes[index], out);
}

mogbus_result_t
mogbus_remote_write(mogbus_t* ctx, const char* name, uint8_t unit, mogbus_space_t space,
		    uint32_t address, uint16_t value)
{
	u32	index;
	val_t	v;
	LOCK(ctx);

	if (!ctx ||
	    !name)
		return MOGBUS_ERR_INVALID;
	index = remote_hub_find(&ctx->remotes, name);
	if (index == REMOTE_MAX)
		return fail(ctx, MOGBUS_ERR_INVALID, "unknown remote '%s'", name);
	if ((space != MOGBUS_COIL && space != MOGBUS_HOLDING) ||
	    address > 0xFFFF ||
	    unit > 247)
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "a remote write needs a coil or holding register at 0-65535 and a unit of 0-247");
	v = space == MOGBUS_COIL ? (val_t){ .type = VAL_BOOL, .b = value != 0 } :
				   (val_t){ .type = VAL_NUM, .n = value };
	if (!ctx->remotes.ops.write(ctx->remotes.ops.hub, (u8)index, unit, (space_kind_t)space, address, &v))
		return fail(ctx, MOGBUS_ERR_INVALID, "remote '%s': request queue full", name);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_remote_read(mogbus_t* ctx, const char* name, uint8_t unit, mogbus_space_t space,
		   uint32_t address, mogbus_device_t* dev, mogbus_space_t into_space,
		   uint32_t into_address)
{
	u32		index;
	u32		point;
	remote_dest_t	dest;
	LOCK(ctx);

	if (!ctx ||
	    !name ||
	    !dev ||
	    dev->owner != ctx)
		return ctx ? fail(ctx, MOGBUS_ERR_INVALID, "a remote read needs a remote name and a device of the context") :
			     MOGBUS_ERR_INVALID;
	index = remote_hub_find(&ctx->remotes, name);
	if (index == REMOTE_MAX)
		return fail(ctx, MOGBUS_ERR_INVALID, "unknown remote '%s'", name);
	if ((unsigned)space >= SPACE_COUNT ||
	    address > 0xFFFF ||
	    unit > 247)
		return fail(ctx, MOGBUS_ERR_INVALID, "a remote read needs a table, an address of 0-65535 and a unit of 0-247");
	point = (unsigned)into_space < SPACE_COUNT ?
		device_find_point(dev, (space_kind_t)into_space, into_address) : DEVICE_MAX_POINTS;
	if (point == DEVICE_MAX_POINTS ||
	    dev->points[point].type == VT_STRING)
		return fail(ctx, MOGBUS_ERR_INVALID, "the target must be the first address of a non-string point");
	if (space_is_bit((space_kind_t)space) != space_is_bit((space_kind_t)into_space))
		return fail(ctx, MOGBUS_ERR_INVALID, "a bit is read into a coil or discrete input, a register into a register");
	dest = (remote_dest_t){ .dev = dev, .to_point = true, .host = true, .space = (u8)into_space,
				.address = into_address };
	if (!ctx->remotes.ops.read(ctx->remotes.ops.hub, (u8)index, unit, (space_kind_t)space, address, &dest))
		return fail(ctx, MOGBUS_ERR_INVALID, "remote '%s': request queue full", name);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_add_device(mogbus_t* ctx, uint8_t unit_id, const char* name, mogbus_device_t** out)
{
	device_t*	dev = NULL;
	LOCK(ctx);

	*out = NULL;
	if (ctx->device_count >= SERVER_MAX_DEVICES)
		return fail(ctx, MOGBUS_ERR_INVALID, "too many devices (max %d per context)", SERVER_MAX_DEVICES);
	if (name &&
	    strlen(name) >= DEVICE_NAME_MAX)
		return fail(ctx, MOGBUS_ERR_INVALID, "device name is too long (max %d bytes)", DEVICE_NAME_MAX - 1);
	dev = device_new(ctx->arena, os_now_ms());
	if (!dev)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory while creating a device");
	dev->unit_id = unit_id;
	dev->owner   = ctx;
	dev->remote_ops = &ctx->remotes.ops;
	strcpy(dev->name, name ? name : "unnamed");
	ctx->devices[ctx->device_count++] = dev;
	*out = dev;
	return MOGBUS_OK;
}

mogbus_device_t*
mogbus_find_device(mogbus_t* ctx, uint8_t unit_id)
{
	LOCK(ctx);
	return find_device(ctx, unit_id);
}

mogbus_result_t
mogbus_device_add_server(mogbus_device_t* dev, const char* id)
{
	mogbus_t*	ctx   = dev->owner;
	u32		count;
	const char*	error;
	LOCK(ctx);

	count = dev->server_count;
	error = device_add_server(dev, id);
	if (error)
		return fail(ctx, MOGBUS_ERR_INVALID, "%s", error);
	if (dev->server_count != count)
	{
		/* Another device with this unit id may already be served by `id`. */
		device_t* other = device_conflict(ctx, dev);

		if (other)
		{
			dev->server_count = count;
			return fail(ctx, MOGBUS_ERR_INVALID,
				    "unit id %u of device '%s' is already used by device '%s' on server '%s'",
				    dev->unit_id, dev->name, other->name, id);
		}
	}
	return MOGBUS_OK;
}

const char*
mogbus_device_server_at(const mogbus_device_t* dev, size_t index)
{
	LOCK(dev ? dev->owner : NULL);

	return index < dev->server_count ? dev->servers[index] : NULL;
}

size_t
mogbus_device_count(const mogbus_t* ctx)
{
	LOCK(ctx);
	return ctx->device_count;
}

mogbus_device_t*
mogbus_device_at(mogbus_t* ctx, size_t index)
{
	LOCK(ctx);
	return index < ctx->device_count ? ctx->devices[index] : NULL;
}

bool
mogbus_device_info(const mogbus_device_t* dev, mogbus_device_info_t* out)
{
	LOCK(dev ? dev->owner : NULL);

	if (!dev || !out)
		return false;
	memset(out, 0, sizeof(*out));
	out->name    = dev->name;
	out->unit_id = dev->unit_id;
	out->any_unit = dev->any_unit;
	for (u32 i = 0; i < dev->point_count; i++)
		out->point_count[dev->points[i].space]++;
	for (u32 i = 0; i < FAULT_KIND_COUNT; i++)
	{
		const fault_t* fault = &dev->faults.by_kind[i];

		if ((dev->faults.present & FAULT_BIT(i)) == 0)
			continue;
		out->faults[i].present        = true;
		out->faults[i].scheduled      = fault->schedule_id != 0;
		out->faults[i].percent        = fault->percent;
		out->faults[i].delay_ms       = fault->delay_ms;
		out->faults[i].code = fault->exception_code;
	}
	out->custom_fc_count = dev->custom_fc_count;
	for (u32 i = 0; i < dev->custom_fc_count; i++)
	{
		out->custom_fcs[i].code = dev->custom_fcs[i].code;
		out->custom_fcs[i].name = dev->custom_fcs[i].name;
	}
	if (dev->gateway &&
	    dev->owner &&
	    dev->gateway_remote < dev->owner->remotes.count)
	{
		out->gateway      = dev->owner->remotes.remotes[dev->gateway_remote]->name;
		out->gateway_unit = dev->gateway_unit;
	}
	return true;
}

bool
mogbus_device_point_at(const mogbus_device_t* dev, uint32_t index, mogbus_point_t* out)
{
	const point_t*	point;
	LOCK(dev ? dev->owner : NULL);

	if (!dev ||
	    !out ||
	    index >= dev->point_count)
		return false;
	point = &dev->points[index];
	memset(out, 0, sizeof(*out));
	out->space       = (mogbus_space_t)point->space;
	out->address     = point->address;
	out->type        = (mogbus_value_type_t)point->type;
	out->word_order  = (mogbus_word_order_t)point->order;
	out->byte_order  = (mogbus_byte_order_t)point->byte_order;
	switch (point->kind)
	{
	case POINT_RAMP: { out->kind = MOGBUS_POINT_RAMP; } break;
	case POINT_CLOCK: { out->kind = MOGBUS_POINT_CLOCK; } break;
	case POINT_MACHINE: { out->kind = MOGBUS_POINT_MACHINE; } break;
	case POINT_MODEL:
	{
		out->kind = point->model.shape == MODEL_SINE ? MOGBUS_POINT_SINE :
			    point->model.shape == MODEL_LAG  ? MOGBUS_POINT_LAG : MOGBUS_POINT_MODEL;
	} break;
	default: { out->kind = MOGBUS_POINT_STATIC; } break;
	}
	if (point->model.shape == MODEL_SINE)
	{
		out->sine.offset    = point->model.offset;
		out->sine.amplitude = point->model.amplitude;
		out->sine.period_ms = point->model.period_ms;
		out->sine.phase_deg = point->model.phase_deg;
	}
	if (point->model.shape == MODEL_LAG)
	{
		out->lag.target_is_point = point->model.target_is_point;
		out->lag.target          = point->model.target_value;
		out->lag.target_space    = (mogbus_space_t)point->model.target_space;
		out->lag.target_address  = point->model.target_address;
		out->lag.tau_ms          = point->model.tau_ms;
		out->lag.has_initial     = point->model.has_initial;
		out->lag.initial         = point->model.initial;
		out->lag.gain            = point->model.gain;
		out->lag.offset          = point->model.offset;
	}
	out->noise.amplitude = point->model.noise.amplitude;
	out->noise.every_ms  = point->model.noise.every_ms;
	out->noise.gaussian  = point->model.noise.gaussian;
	out->degradation.after_ms              = point->model.degradation.after_ms;
	out->degradation.drift_per_hour        = point->model.degradation.drift_per_hour;
	out->degradation.noise_growth_per_hour = point->model.degradation.noise_growth_per_hour;
	out->degradation.has_stuck             = point->model.degradation.has_stuck;
	out->degradation.stuck_after_ms        = point->model.degradation.stuck_after_ms;
	out->degradation.has_fail              = point->model.degradation.has_fail;
	out->degradation.fail_after_ms         = point->model.degradation.fail_after_ms;
	out->length      = point->length;
	out->read_only   = point->read_only;
	out->clock_field = (mogbus_clock_field_t)point->clock_field;
	out->clock_utc   = point->clock_utc;
	out->note        = point->note;
	return true;
}

bool
mogbus_device_action_at(const mogbus_device_t* dev, uint32_t index, mogbus_action_t* out)
{
	const action_instance_t* inst;
	LOCK(dev ? dev->owner : NULL);

	inst = device_action_at(dev, index);

	if (!inst || !out)
		return false;
	memset(out, 0, sizeof(*out));
	out->space       = (mogbus_space_t)inst->space;
	out->address     = inst->address;
	out->on_write    = inst->event == ACTION_ON_WRITE;
	out->name        = inst->name;
	out->param_count = inst->param_count;
	for (u32 i = 0; i < inst->param_count && i < ARRAY_COUNT(out->params); i++)
	{
		out->params[i].name    = inst->defs[i].name;
		out->params[i].is_bool = inst->vars[i].type == VAL_BOOL;
		out->params[i].flag    = inst->vars[i].b;
		out->params[i].number  = inst->vars[i].n;
	}
	return true;
}

mogbus_result_t
mogbus_device_set_action_param(mogbus_device_t* dev, mogbus_space_t space, uint32_t address,
			       bool on_write, const char* name, double value)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	action_event_t	event = on_write ? ACTION_ON_WRITE : ACTION_ON_READ;
	val_t		current = { 0 };
	val_t		next = { 0 };
	LOCK(ctx);

	if (!dev ||
	    !name ||
	    (unsigned)space >= SPACE_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "device, space and parameter name are required");
	if (!device_action_param_get(dev, (space_kind_t)space, address, event, name, &current))
	{
		return fail(ctx, MOGBUS_ERR_INVALID, "no parameter '%s' on the %s action at %s %u", name,
			    on_write ? "on-write" : "on-read", space_name((space_kind_t)space), address);
	}
	if (!isfinite(value))
		return fail(ctx, MOGBUS_ERR_INVALID, "parameter value must be a finite number");
	next.type = current.type;
	if (current.type == VAL_BOOL)
	{
		if (value != 0 &&
		    value != 1)
			return fail(ctx, MOGBUS_ERR_INVALID, "boolean parameter '%s' takes 0 or 1", name);
		next.b = value != 0;
	}
	else
		next.n = value;
	device_action_param_set(dev, (space_kind_t)space, address, event, name, &next);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_get_action_param(mogbus_device_t* dev, mogbus_space_t space, uint32_t address,
			       bool on_write, const char* name, double* out)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	val_t		v = { 0 };
	LOCK(ctx);

	if (!dev ||
	    !name ||
	    !out ||
	    (unsigned)space >= SPACE_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "device, space, parameter name and output are required");
	if (!device_action_param_get(dev, (space_kind_t)space, address,
				     on_write ? ACTION_ON_WRITE : ACTION_ON_READ, name, &v))
	{
		return fail(ctx, MOGBUS_ERR_INVALID, "no parameter '%s' on the %s action at %s %u", name,
			    on_write ? "on-write" : "on-read", space_name((space_kind_t)space), address);
	}
	*out = v.type == VAL_BOOL ? (v.b ? 1 : 0) : v.n;
	return MOGBUS_OK;
}

uint64_t
mogbus_now_ms(void)
{
	return os_now_ms();
}

void
mogbus_rtu_timing(uint32_t baud, uint32_t frame_gap_ms, uint32_t* t35_us, uint32_t* gap_ms)
{
	if (t35_us)
		*t35_us = rtu_t35_us(baud);
	if (gap_ms)
		*gap_ms = rtu_effective_gap_ms(frame_gap_ms, baud);
}

mogbus_result_t
mogbus_device_add_point(mogbus_device_t* dev, const mogbus_point_t* in)
{
	mogbus_t*	ctx   = dev ? dev->owner : NULL;
	point_t		point = { 0 };
	const char*	error = NULL;
	LOCK(ctx);

	if (!dev ||
	    !in)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and point are required");
	if (dev->gateway)
		return fail(ctx, MOGBUS_ERR_INVALID, "device '%s' is a gateway, it has no points", dev->name);
	if ((unsigned)in->space >= SPACE_COUNT ||
	    (unsigned)in->type > MOGBUS_TYPE_STRING ||
	    (unsigned)in->word_order > MOGBUS_WORDS_LOW_FIRST ||
	    (unsigned)in->byte_order > MOGBUS_BYTES_LITTLE ||
	    (in->kind != MOGBUS_POINT_STATIC &&
	     in->kind != MOGBUS_POINT_RAMP &&
	     in->kind != MOGBUS_POINT_CLOCK &&
	     in->kind != MOGBUS_POINT_SINE &&
	     in->kind != MOGBUS_POINT_LAG) ||
	    (unsigned)in->clock_field > MOGBUS_CLOCK_UNIX ||
	    (unsigned)in->ramp.mode > MOGBUS_RAMP_HOLD)
	{
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "point has an invalid space, type, word order, byte order, kind, clock field or ramp mode");
	}
	point.space   = (space_kind_t)in->space;
	point.address = in->address;
	point.type    = (value_type_t)in->type;
	point.order   = (word_order_t)in->word_order;
	point.byte_order = (byte_order_t)in->byte_order;
	point.read_only  = in->read_only;
	point.note       = in->note;
	if (point.type == VT_STRING)
	{
		if (in->length > DEVICE_MAX_STRING_REGISTERS)
		{
			return fail(ctx, MOGBUS_ERR_INVALID, "string length must be between 1 and 123 registers");
		}
		point.length = (u16)in->length;
		point.text   = in->text;
	}
	point.clock_field = (clock_field_t)in->clock_field;
	point.clock_utc   = in->clock_utc;
	switch (in->kind)
	{
	case MOGBUS_POINT_CLOCK:
	{
		point.kind         = POINT_CLOCK;
		point.static_value = 0;
	} break;
	case MOGBUS_POINT_RAMP:
	{
		if (space_is_bit(point.space))
		{
			return fail(ctx, MOGBUS_ERR_INVALID, "coils and discrete inputs can only be static");
		}
		point.kind = POINT_RAMP;
		point.ramp = (ramp_params_t){
			.from     = in->ramp.from,
			.to       = in->ramp.to,
			.step     = in->ramp.step,
			.every_ms = in->ramp.every_ms,
			.mode     = (ramp_mode_t)in->ramp.mode,
		};
	} break;
	case MOGBUS_POINT_SINE:
	case MOGBUS_POINT_LAG:
	{
		model_t*	model = &point.model;

		if (space_is_bit(point.space) ||
		    point.type == VT_STRING)
			return fail(ctx, MOGBUS_ERR_INVALID, "sine and lag points need a register type");
		point.kind = POINT_MODEL;
		if (in->kind == MOGBUS_POINT_SINE)
		{
			model->shape     = MODEL_SINE;
			model->offset    = in->sine.offset;
			model->amplitude = in->sine.amplitude;
			model->period_ms = in->sine.period_ms;
			model->phase_deg = in->sine.phase_deg;
		}
		else
		{
			if ((unsigned)in->lag.target_space >= SPACE_COUNT ||
			    in->lag.target_address >= 65536)
				return fail(ctx, MOGBUS_ERR_INVALID, "lag target has an invalid table or address");
			if (in->lag.target_is_point &&
			    (space_kind_t)in->lag.target_space == point.space &&
			    in->lag.target_address == point.address)
				return fail(ctx, MOGBUS_ERR_INVALID, "a lag cannot follow itself");
			model->shape           = MODEL_LAG;
			model->target_is_point = in->lag.target_is_point;
			model->target_value    = in->lag.target_is_point ? 0 : in->lag.target;
			model->target_space    = (u32)in->lag.target_space;
			model->target_address  = in->lag.target_address;
			model->tau_ms          = in->lag.tau_ms;
			model->has_initial     = in->lag.has_initial;
			model->initial         = in->lag.has_initial ? in->lag.initial : 0;
			model->gain            = in->lag.gain != 0 ? in->lag.gain : 1.0;
			model->offset          = in->lag.offset;
		}
	} break;
	default:
	{
		point.kind = POINT_STATIC;
		if (space_is_bit(point.space))
			point.static_value = in->value != 0 ? 1.0 : 0.0;
		else if (!isfinite(in->value) &&
			 point.type != VT_F32 &&
			 point.type != VT_F64)
		{
			return fail(ctx, MOGBUS_ERR_INVALID,
				    "only float32 and float64 static values can be NaN or infinity");
		}
		else
			point.static_value = in->value;
	} break;
	}

	if (in->kind != MOGBUS_POINT_CLOCK)
	{
		model_t*	model = &point.model;

		if (in->noise.amplitude != 0)
		{
			if (in->noise.every_ms > 86400000)
				return fail(ctx, MOGBUS_ERR_INVALID, "noise every_ms must be between 1 and 86400000");
			model->noise.amplitude = in->noise.amplitude;
			model->noise.every_ms  = in->noise.every_ms != 0 ? in->noise.every_ms : 1000;
			model->noise.gaussian  = in->noise.gaussian;
		}
		if (!(in->degradation.noise_growth_per_hour >= 0))
			return fail(ctx, MOGBUS_ERR_INVALID, "degradation noise growth must be 0 or more");
		model->degradation.after_ms              = in->degradation.after_ms;
		model->degradation.drift_per_hour        = in->degradation.drift_per_hour;
		model->degradation.noise_growth_per_hour = in->degradation.noise_growth_per_hour;
		model->degradation.has_stuck             = in->degradation.has_stuck;
		model->degradation.stuck_after_ms        = in->degradation.stuck_after_ms;
		model->degradation.has_fail              = in->degradation.has_fail;
		model->degradation.fail_after_ms         = in->degradation.fail_after_ms;
		/* A static value with noise or degradation is evaluated like a model; a ramp keeps its own kind. */
		if (point.kind == POINT_STATIC &&
		    (model->noise.amplitude > 0 ||
		     model_has_degradation(model)))
			point.kind = POINT_MODEL;
	}
	else if (in->noise.amplitude != 0 ||
		 in->degradation.drift_per_hour != 0 ||
		 in->degradation.noise_growth_per_hour != 0 ||
		 in->degradation.has_stuck ||
		 in->degradation.has_fail)
		return fail(ctx, MOGBUS_ERR_INVALID, "clock points cannot have noise or degradation");

	error = device_add_point(dev, &point);
	return error ?
	    fail(ctx, MOGBUS_ERR_INVALID, "%s %u: %s", space_name(point.space), point.address, error) :
	    MOGBUS_OK;
}

mogbus_fault_t
mogbus_fault_defaults(mogbus_fault_kind_t kind)
{
	(void)kind;
	return (mogbus_fault_t){ .percent = 100, .mode = MOGBUS_CORRUPT_PDU };
}

mogbus_result_t
mogbus_device_set_fault(mogbus_device_t* dev, mogbus_fault_kind_t kind, const mogbus_fault_t* in)
{
	mogbus_t*	ctx   = dev ? dev->owner : NULL;
	fault_t		fault = { 0 };
	const char*	error = NULL;
	bool		any_server = false;
	LOCK(ctx);

	if (!dev ||
	    !in ||
	    (unsigned)kind >= FAULT_KIND_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "device, fault and a valid fault kind are required");
	if (kind != MOGBUS_FAULT_DELAY &&
	    in->delay_ms != 0)
		return fail(ctx, MOGBUS_ERR_INVALID, "delay_ms is only valid for kind delay");
	if (kind != MOGBUS_FAULT_EXCEPTION &&
	    in->code != 0)
		return fail(ctx, MOGBUS_ERR_INVALID, "code is only valid for kind exception");
	if (in->schedule_count > MOGBUS_FAULT_MAX_STEPS)
		return fail(ctx, MOGBUS_ERR_INVALID, "a schedule has at most %d steps", MOGBUS_FAULT_MAX_STEPS);
	if (in->schedule_count != 0 &&
	    in->percent != 0)
		return fail(ctx, MOGBUS_ERR_INVALID, "percent cannot be combined with a schedule");
	if ((unsigned)in->mode > MOGBUS_CORRUPT_CHECKSUM)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid corrupt mode");
	fault.delay_ms       = in->delay_ms;
	fault.exception_code = in->code;
	fault.percent        = in->schedule_count != 0 ? 100 : in->percent;
	fault.corrupt_mode   = kind == MOGBUS_FAULT_CORRUPT ? (fault_corrupt_mode_t)(in->mode + 1) :
			       FAULT_CORRUPT_NONE;
	for (u32 i = 0; i < in->schedule_count; i++)
	{
		if (in->schedule[i].after_ms > 86400000 ||
		    in->schedule[i].count < 1 ||
		    in->schedule[i].count > 1000000)
			return fail(ctx, MOGBUS_ERR_INVALID,
				    "schedule step %u: after_ms must be 0-86400000 and count 1-1000000", i + 1);
		fault.schedule[i] = (fault_schedule_step_t){
			.after_ms = in->schedule[i].after_ms,
			.count    = in->schedule[i].count,
		};
	}
	if (in->schedule_count != 0)
	{
		fault.schedule_count = (u8)in->schedule_count;
		fault.schedule_id    = fault_schedule_hash(&fault);
	}
	for (u32 i = 0; i < MOGBUS_MAX_SERVERS; i++)
	{
		const mogbus_server_t*	server = ctx->servers[i];
		mogbus_mode_t		mode;
		bool			serves = false;

		if (!server ||
		    !server->in_use)
			continue;
		for (u32 d = 0; d < server->device_count; d++)
			serves = serves || server->devices[d] == dev;
		if (!serves)
			continue;
		mode = server->server.mode;
		any_server = true;
		error = fault_check((fault_kind_t)kind, &fault,
				    mode_is(mode, MODE_TCP), mode_is(mode, MODE_MBAP));
		if (error)
			return fail(ctx, MOGBUS_ERR_INVALID, "%s", error);
	}
	if (!any_server)
	{
		error = fault_check((fault_kind_t)kind, &fault, true, false);
		if (error)
			return fail(ctx, MOGBUS_ERR_INVALID, "%s", error);
	}
	fault_set_install(&dev->faults, &dev->fault_runtime, (fault_kind_t)kind, &fault);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_clear_fault(mogbus_device_t* dev, mogbus_fault_kind_t kind)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);

	if (!dev ||
	    (unsigned)kind >= FAULT_KIND_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and a valid fault kind are required");
	if (!fault_set_remove(&dev->faults, &dev->fault_runtime, (fault_kind_t)kind))
		return fail(ctx, MOGBUS_ERR_INVALID, "fault is not set");
	return MOGBUS_OK;
}

/** @brief The host's handler and user pointer of one custom fault, the `user` of its trampoline. */
struct custom_fault_holder_t
{
	mogbus_fault_fn	fn;
	void*		user;
};

/* Internal handler of a fault set through the API: maps the request onto the public types. */
static bool
custom_fault_trampoline(void* user, device_t* dev, const fault_target_t* in_target,
			const fault_request_t* request, bool fired)
{
	const struct custom_fault_holder_t*	holder = user;
	mogbus_fault_target_t			target;
	mogbus_access_t				access;

	if (holder == NULL ||
	    holder->fn == NULL ||
	    in_target == NULL ||
	    request == NULL)
		return false;
	target = (mogbus_fault_target_t){ .kind = (mogbus_fault_target_kind_t)in_target->kind };
	access = (mogbus_access_t){
		.kind          = MOGBUS_ACCESS_READ,
		.space         = (mogbus_space_t)request->space,
		.address       = request->address,
		.count         = request->has_range ? request->count : 0,
		.function_code = request->fc,
		.target        = MOGBUS_TARGET_TABLE,
	};

	switch (request->fc)
	{
	case FC_WRITE_SINGLE_COIL:
	case FC_WRITE_SINGLE_REGISTER:
	case FC_WRITE_MULTIPLE_COILS:
	case FC_WRITE_MULTIPLE_REGISTERS:
	case FC_MASK_WRITE_REGISTER:
	{
		access.kind = MOGBUS_ACCESS_WRITE;
	} break;
	default: {} break;
	}
	if (!request->has_range)
	{
		access.space   = MOGBUS_COIL;
		access.address = 0;
	}
	if (in_target->kind == FAULT_TARGET_POINT)
	{
		target.point.space   = (mogbus_space_t)in_target->space;
		target.point.address = in_target->address;
	}
	return holder->fn(holder->user, dev, &target, &access, fired) == MOGBUS_OK;
}

mogbus_custom_fault_t
mogbus_custom_fault_defaults(void)
{
	mogbus_custom_fault_t out = { 0 };

	out.percent = 100;
	out.fire    = 1;
	return out;
}

mogbus_result_t
mogbus_device_set_custom_fault(mogbus_device_t* dev, const mogbus_custom_fault_t* in)
{
	mogbus_t*			ctx    = dev ? dev->owner : NULL;
	fault_custom_t			fault  = fault_custom_defaults();
	struct custom_fault_holder_t*	pool;
	struct custom_fault_holder_t*	holder = NULL;
	const char*			error;
	bool				replaces = false;
	LOCK(ctx);

	if (!dev ||
	    !in)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and custom fault are required");
	if (dev->custom_running)
		return fail(ctx, MOGBUS_ERR_INVALID, "custom faults cannot be changed from a custom fault handler");
	if (!in->fn)
		return fail(ctx, MOGBUS_ERR_INVALID, "a custom fault needs a handler");
	if (in->schedule_count > MOGBUS_FAULT_MAX_STEPS ||
	    in->fc_count > MOGBUS_CUSTOM_FAULT_MAX_FCS)
		return fail(ctx, MOGBUS_ERR_INVALID, "too many schedule steps or function codes");
	if ((unsigned)in->target.kind >= MOGBUS_FAULT_TARGET_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid custom fault target kind");
	memcpy(fault.name, in->name, sizeof(fault.name));
	fault.percent        = in->percent;
	fault.every          = in->every;
	fault.fire           = in->fire;
	fault.schedule_count = (u8)in->schedule_count;
	for (u32 i = 0; i < in->schedule_count; i++)
	{
		if (in->schedule[i].after_ms > 86400000 ||
		    in->schedule[i].count < 1 ||
		    in->schedule[i].count > 1000000)
			return fail(ctx, MOGBUS_ERR_INVALID,
				    "schedule step %u: after_ms must be 0-86400000 and count 1-1000000", i + 1);
		fault.schedule[i] = (fault_schedule_step_t){
			.after_ms = in->schedule[i].after_ms,
			.count    = in->schedule[i].count,
		};
	}
	fault.fc_count = (u8)in->fc_count;
	memcpy(fault.fcs, in->fcs, sizeof(fault.fcs));
	fault.address_filter = in->address_filter;
	fault.address_first  = in->address_first;
	fault.address_last   = in->address_last;
	fault.target.kind    = (fault_target_kind_t)in->target.kind;
	if (in->target.kind == MOGBUS_FAULT_TARGET_POINT)
	{
		if ((unsigned)in->target.point.space >= SPACE_COUNT)
			return fail(ctx, MOGBUS_ERR_INVALID, "invalid table in the custom fault target");
		fault.target.space   = (u8)in->target.point.space;
		fault.target.address = in->target.point.address;
	}
	fault.fn = custom_fault_trampoline;
	error = fault_custom_check(&fault);
	if (error)
		return fail(ctx, MOGBUS_ERR_INVALID, "%s", error);
	if (fault.target.kind == FAULT_TARGET_POINT &&
	    device_find_point(dev, (space_kind_t)fault.target.space, fault.target.address) == DEVICE_MAX_POINTS)
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "the custom fault target is not the first address of a configured point");
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		const fault_custom_t* old = &dev->custom_faults.faults[i];

		if (strncmp(old->name, fault.name, FAULT_CUSTOM_NAME_MAX) == 0)
		{
			replaces = true;
			holder   = old->fn == custom_fault_trampoline ? old->user : NULL;
		}
	}
	if (!replaces &&
	    dev->custom_faults.count >= FAULT_MAX_CUSTOM)
		return fail(ctx, MOGBUS_ERR_INVALID, "a device can have at most %d custom faults",
			    (int)FAULT_MAX_CUSTOM);
	/* One holder per installable fault, allocated on first use and handed out again after a clear. */
	if (!dev->custom_holders)
		dev->custom_holders = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct custom_fault_holder_t,
							       FAULT_MAX_CUSTOM,
							       _Alignof(struct custom_fault_holder_t));
	pool = dev->custom_holders;
	if (!pool)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory while installing the custom fault");
	for (u32 i = 0; !holder && i < FAULT_MAX_CUSTOM; i++)
	{
		bool used = false;

		for (u32 f = 0; f < dev->custom_faults.count; f++)
			used = used || dev->custom_faults.faults[f].user == &pool[i];
		if (!used)
			holder = &pool[i];
	}
	if (!holder)
		return fail(ctx, MOGBUS_ERR_NOMEM, "no handler slot left for the custom fault");
	holder->fn   = in->fn;
	holder->user = in->user;
	fault.user   = holder;
	if (!device_install_custom_fault(dev, &fault))
		return fail(ctx, MOGBUS_ERR_INVALID, "cannot install the custom fault");
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_clear_custom_fault(mogbus_device_t* dev, const char* name)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);

	if (!dev ||
	    !name)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and custom fault name are required");
	if (dev->custom_running)
		return fail(ctx, MOGBUS_ERR_INVALID, "custom faults cannot be changed from a custom fault handler");
	if (!device_remove_custom_fault(dev, name))
		return fail(ctx, MOGBUS_ERR_INVALID, "the device has no custom fault named '%s'", name);
	return MOGBUS_OK;
}

uint32_t
mogbus_device_custom_fault_count(const mogbus_device_t* dev)
{
	LOCK(dev ? dev->owner : NULL);

	return dev ? dev->custom_faults.count : 0;
}

bool
mogbus_device_custom_fault_at(const mogbus_device_t* dev, uint32_t index, mogbus_custom_fault_t* out)
{
	const fault_custom_t*	fault;
	LOCK(dev ? dev->owner : NULL);

	if (!dev ||
	    !out ||
	    index >= dev->custom_faults.count)
		return false;
	fault = &dev->custom_faults.faults[index];
	memset(out, 0, sizeof(*out));
	memcpy(out->name, fault->name, sizeof(out->name));
	out->percent        = fault->percent;
	out->every          = fault->every;
	out->fire           = fault->fire;
	out->schedule_count = fault->schedule_count;
	for (u32 i = 0; i < fault->schedule_count; i++)
	{
		out->schedule[i].after_ms = fault->schedule[i].after_ms;
		out->schedule[i].count    = fault->schedule[i].count;
	}
	out->fc_count = fault->fc_count;
	memcpy(out->fcs, fault->fcs, sizeof(out->fcs));
	out->address_filter = fault->address_filter;
	out->address_first  = fault->address_first;
	out->address_last   = fault->address_last;
	out->target.kind    = (mogbus_fault_target_kind_t)fault->target.kind;
	if (fault->target.kind == FAULT_TARGET_POINT)
	{
		out->target.point.space   = (mogbus_space_t)fault->target.space;
		out->target.point.address = fault->target.address;
	}
	if (fault->fn == custom_fault_trampoline)
	{
		const struct custom_fault_holder_t* holder = fault->user;

		out->fn   = holder->fn;
		out->user = holder->user;
	}
	return true;
}

mogbus_result_t
mogbus_device_read(mogbus_device_t* dev, mogbus_space_t space, uint32_t address,
		   uint32_t count, uint16_t* out)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);

	if ((unsigned)space >= SPACE_COUNT ||
	    count == 0 ||
	    !out)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid table, count or output buffer");
	device_tick(dev, os_now_ms());
	if (!device_read(dev, (space_kind_t)space, address, count, out))
		return fail(ctx, MOGBUS_ERR_INVALID, "an address in %u..%u is undefined or out of range",
			    address, address + count - 1);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_write(mogbus_device_t* dev, mogbus_space_t space, uint32_t address,
		    uint32_t count, const uint16_t* in)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);

	if ((unsigned)space >= SPACE_COUNT ||
	    count == 0 ||
	    !in)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid table, count or input buffer");
	if (space_is_bit((space_kind_t)space))
	{
		for (u32 i = 0; i < count; i++)
		{
			if (in[i] > 1)
				return fail(ctx, MOGBUS_ERR_INVALID, "bit tables accept only 0 or 1");
		}
	}
	device_tick(dev, os_now_ms());
	if (!device_write(dev, (space_kind_t)space, address, count, in))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "an address in %u..%u is undefined, out of range or driven by a machine or the host",
			    address, address + count - 1);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_get_value(mogbus_device_t* dev, mogbus_space_t space, uint32_t address, double* out)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	val_t		val;
	LOCK(ctx);

	if ((unsigned)space >= SPACE_COUNT ||
	    !out)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid table or output pointer");
	device_tick(dev, os_now_ms());
	if (!device_get_point(dev, (space_kind_t)space, address, &val))
		return fail(ctx, MOGBUS_ERR_INVALID, "no numeric point starts at address %u", address);
	*out = val.type == VAL_BOOL ? (val.b ? 1.0 : 0.0) : val.n;
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_value(mogbus_device_t* dev, mogbus_space_t space, uint32_t address, double value)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	val_t		val = { 0 };
	LOCK(ctx);

	if ((unsigned)space >= SPACE_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid table");
	device_tick(dev, os_now_ms());
	if (space_is_bit((space_kind_t)space))
	{
		val.type = VAL_BOOL;
		val.b    = value != 0;
	}
	else
	{
		val.type = VAL_NUM;
		val.n    = value;
	}
	if (!device_set_point(dev, (space_kind_t)space, address, &val))
		return fail(ctx, MOGBUS_ERR_INVALID, "no numeric point starts at address %u", address);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_get_string(mogbus_device_t* dev, mogbus_space_t space, uint32_t address,
			 char* out, size_t size)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if ((unsigned)space >= SPACE_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid table");
	if (!device_get_string(dev, (space_kind_t)space, address, out, size))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "no string point starts at address %u, or the buffer is too small", address);
	return MOGBUS_OK;
}

/** @brief The host's hook and user pointer of one device, the `user` of its trampoline. */
struct access_hook_t
{
	mogbus_access_fn fn;
	void*		user;
};

/* Device-level hook: maps the layer-neutral access onto the public one. */
static u8
access_trampoline(void* user, device_t* dev, const device_access_t* in)
{
	const struct access_hook_t*	hook   = user;
	mogbus_access_t			access = {
		.kind          = in->write ? MOGBUS_ACCESS_WRITE : MOGBUS_ACCESS_READ,
		.space         = (mogbus_space_t)in->space,
		.address       = in->address,
		.count         = in->count,
		.values        = in->values,
		.function_code = in->function_code,
		.target        = (mogbus_access_target_t)in->target,
		.file          = in->file_no,
		.node          = in->node_id,
		.subindex      = in->subindex,
		.index         = in->index,
		.data          = in->data,
		.data_len      = in->data_len,
	};

	return hook->fn(hook->user, dev, &access);
}

/** @brief The host's post-write hook and user pointer of one device, the `user` of its trampoline. */
struct written_hook_t
{
	mogbus_written_fn fn;
	void*		user;
};

static void
written_trampoline(void* user, device_t* dev, const device_access_t* in)
{
	const struct written_hook_t*	hook   = user;
	mogbus_access_t			access = {
		.kind          = MOGBUS_ACCESS_WRITE,
		.space         = (mogbus_space_t)in->space,
		.address       = in->address,
		.count         = in->count,
		.values        = in->values,
		.function_code = in->function_code,
		.target        = (mogbus_access_target_t)in->target,
		.file          = in->file_no,
	};

	hook->fn(hook->user, dev, &access);
}

mogbus_result_t
mogbus_device_add_file_record(mogbus_device_t* dev, uint16_t file, uint16_t record, uint16_t count,
			      const uint16_t* values)
{
	mogbus_t*	ctx   = dev ? dev->owner : NULL;
	const char*	error = NULL;
	LOCK(ctx);

	if (!dev ||
	    !values)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and values are required");
	error = device_add_file_record(dev, file, record, count, values);
	return error ? fail(ctx, MOGBUS_ERR_INVALID, "%s", error) : MOGBUS_OK;
}

mogbus_result_t
mogbus_device_read_file_records(mogbus_device_t* dev, uint16_t file, uint16_t record, uint16_t count,
				uint16_t* out)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if (!dev ||
	    !out)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and output buffer are required");
	if (!device_read_file_records(dev, file, record, count, out))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "file %u records %u..%u are not all defined", file, record, record + count - 1);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_write_file_records(mogbus_device_t* dev, uint16_t file, uint16_t record, uint16_t count,
				 const uint16_t* values)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if (!dev ||
	    !values)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and values are required");
	if (!device_write_file_records(dev, file, record, count, values))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "file %u records %u..%u are not all defined", file, record, record + count - 1);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_add_fifo(mogbus_device_t* dev, uint16_t address, uint16_t count, const uint16_t* values)
{
	mogbus_t*	ctx   = dev ? dev->owner : NULL;
	const char*	error = NULL;
	LOCK(ctx);

	if (!dev ||
	    (count > 0 && !values))
		return fail(ctx, MOGBUS_ERR_INVALID, "device and values are required");
	error = device_add_fifo(dev, address, count, values);
	return error ? fail(ctx, MOGBUS_ERR_INVALID, "%s", error) : MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_fifo(mogbus_device_t* dev, uint16_t address, uint16_t count, const uint16_t* values)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if (!dev ||
	    (count > 0 && !values))
		return fail(ctx, MOGBUS_ERR_INVALID, "device and values are required");
	if (!device_set_fifo(dev, address, count, values))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "no FIFO is defined at address %u, or it cannot hold %u values", address, count);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_add_canopen_object(mogbus_device_t* dev, uint8_t node, uint16_t index, uint8_t subindex,
				 uint16_t length, const uint8_t* data)
{
	mogbus_t*	ctx   = dev ? dev->owner : NULL;
	const char*	error = NULL;
	LOCK(ctx);

	if (!dev ||
	    !data)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and data are required");
	error = device_add_canopen_object(dev, node, index, subindex, length, data);
	return error ? fail(ctx, MOGBUS_ERR_INVALID, "%s", error) : MOGBUS_OK;
}

mogbus_result_t
mogbus_device_read_canopen(mogbus_device_t* dev, uint8_t node, uint16_t index, uint8_t subindex,
			   uint16_t offset, uint16_t count, uint8_t* out)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if (!dev ||
	    !out)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and output buffer are required");
	if (!device_canopen_read(dev, node, index, subindex, offset, count, out))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "CANopen object %u:%04X:%u does not exist or the range is outside its length",
			    node, index, subindex);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_write_canopen(mogbus_device_t* dev, uint8_t node, uint16_t index, uint8_t subindex,
			    uint16_t offset, uint16_t count, const uint8_t* data)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if (!dev ||
	    !data)
		return fail(ctx, MOGBUS_ERR_INVALID, "device and data are required");
	if (!device_canopen_write(dev, node, index, subindex, offset, count, data))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "CANopen object %u:%04X:%u does not exist or the range is outside its length",
			    node, index, subindex);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_gateway(mogbus_device_t* dev, const char* remote, uint8_t unit)
{
	mogbus_t*	ctx   = dev ? dev->owner : NULL;
	u32		index = REMOTE_MAX;
	LOCK(ctx);

	if (!ctx)
		return fail(ctx, MOGBUS_ERR_INVALID, "a device is required");
	if (!remote)
	{
		dev->gateway      = false;
		dev->gateway_unit = 0;
		return MOGBUS_OK;
	}
	index = remote_hub_find(&ctx->remotes, remote);
	if (index == REMOTE_MAX)
		return fail(ctx, MOGBUS_ERR_INVALID, "unknown remote '%s'", remote);
	if (dev->point_count > 0 ||
	    dev->machines ||
	    dev->actions ||
	    dev->custom_fc_count > 0)
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "device '%s' has points, machines or function codes, a gateway device has none", dev->name);
	dev->gateway        = true;
	dev->gateway_remote = (u8)index;
	dev->gateway_unit   = unit;
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_any_unit(mogbus_device_t* dev, bool on)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);

	if (!ctx)
		return fail(ctx, MOGBUS_ERR_INVALID, "a device is required");
	for (u32 i = 0; on && i < ctx->device_count; i++)
	{
		if (ctx->devices[i] != dev &&
		    ctx->devices[i]->any_unit)
			return fail(ctx, MOGBUS_ERR_INVALID, "device '%s' already answers every unit id",
				    ctx->devices[i]->name);
	}
	dev->any_unit = on;
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_access_hook(mogbus_device_t* dev, mogbus_access_fn fn, void* user)
{
	mogbus_t*		ctx  = dev ? dev->owner : NULL;
	struct access_hook_t*	hook = NULL;
	LOCK(ctx);

	if (!dev)
		return fail(NULL, MOGBUS_ERR_INVALID, "a device is required");
	if (!fn)
	{
		dev->access_fn   = NULL;
		dev->access_user = NULL;
		return MOGBUS_OK;
	}
	/* The holder is allocated once per device and reused by later calls. */
	hook = dev->access_fn == access_trampoline ? dev->access_user : ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct access_hook_t, 1, _Alignof(struct access_hook_t));
	if (!hook)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory while installing the hook");
	hook->fn         = fn;
	hook->user       = user;
	dev->access_fn   = access_trampoline;
	dev->access_user = hook;
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_written_hook(mogbus_device_t* dev, mogbus_written_fn fn, void* user)
{
	mogbus_t*		ctx  = dev ? dev->owner : NULL;
	struct written_hook_t*	hook = NULL;
	LOCK(ctx);

	if (!dev)
		return fail(NULL, MOGBUS_ERR_INVALID, "a device is required");
	if (!fn)
	{
		dev->written_fn   = NULL;
		dev->written_user = NULL;
		return MOGBUS_OK;
	}
	hook = dev->written_fn == written_trampoline ? dev->written_user : ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct written_hook_t, 1, _Alignof(struct written_hook_t));
	if (!hook)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory while installing the hook");
	hook->fn          = fn;
	hook->user        = user;
	dev->written_fn   = written_trampoline;
	dev->written_user = hook;
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_device_set_string(mogbus_device_t* dev, mogbus_space_t space, uint32_t address,
			 const char* text)
{
	mogbus_t*	ctx = dev ? dev->owner : NULL;
	LOCK(ctx);
	if ((unsigned)space >= SPACE_COUNT)
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid table");
	if (!device_set_string(dev, (space_kind_t)space, address, text))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "no string point starts at address %u, or the text is too long", address);
	return MOGBUS_OK;
}

mogbus_server_options_t
mogbus_server_options_defaults(void)
{
	return (mogbus_server_options_t){
		.mode                           = MOGBUS_MODE_TCP,
		.http_port                      = SERVER_DEFAULT_HTTP_PORT,
		.bind_address                   = "127.0.0.1",
		.port                           = SERVER_DEFAULT_PORT,
		.fd                             = -1,
		.idle_timeout_ms                = SERVER_DEFAULT_IDLE_TIMEOUT_MS,
		.baud                           = SERVER_DEFAULT_BAUD,
		.data_bits                      = 8,
		.parity                         = MOGBUS_PARITY_NONE,
		.stop_bits                      = 1,
		.tls_handshake_timeout_ms       = SERVER_DEFAULT_TLS_HANDSHAKE_TIMEOUT_MS,
		.tls_require_client_certificate = true,
		.tls_min_version                = MOGBUS_TLS_1_2,
	};
}

/** @brief Copies src into dst; NULL stays NULL and a too-long string fails with *ok = false. */
static const char*
copy_string(mogbus_t* ctx, char* dst, size_t cap, const char* src, const char* what, bool* ok)
{
	if (!src)
		return NULL;
	if (strlen(src) >= cap)
	{
		fail(ctx, MOGBUS_ERR_INVALID, "%s is too long (max %zu bytes)", what, cap - 1);
		*ok = false;
		return NULL;
	}
	strcpy(dst, src);
	return dst;
}

/**
 * @brief The validation shared by create and mogbus_server_check(): fails for no devices, a
 *        missing path or fd, a bad serial line, over-long strings and unusable TLS files.
 *
 * `o` borrows its strings; they are copied into `st`, so the caller's storage may go away, and
 * `o` is repointed at the copies. Opens nothing.
 */
static mogbus_result_t
validate_options(mogbus_t* ctx, server_options_t* o, struct strings_t* st, device_t** devices, u32* count)
{
	bool ok = true;

	*count = 0;
	for (u32 i = 0; i < ctx->device_count; i++)
	{
		if (device_serves(ctx->devices[i], o->id))
			devices[(*count)++] = ctx->devices[i];
	}
	if (ctx->device_count == 0)
		return fail(ctx, MOGBUS_ERR_INVALID, "the context has no devices to serve");
	if (*count == 0 &&
	    o->id)
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "no device is assigned to server '%s'; see mogbus_device_add_server()", o->id);
	if (*count == 0)
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "every device is assigned to a named server; a server without id serves the devices that list none");
	for (u32 i = 0; i < *count; i++)
	{
		for (u32 j = 0; j < i; j++)
		{
			if (devices[j]->unit_id == devices[i]->unit_id)
				return fail(ctx, MOGBUS_ERR_INVALID,
					    "unit id %u is used by devices '%s' and '%s' of the same server; "
					    "assign them to different servers with mogbus_device_add_server()",
					    devices[i]->unit_id, devices[j]->name, devices[i]->name);
		}
	}
	if (o->id &&
	    !o->id[0])
		return fail(ctx, MOGBUS_ERR_INVALID, "server id must not be empty");
	for (u32 i = 0; o->id && i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] &&
		    ctx->servers[i]->in_use &&
		    strcmp(ctx->servers[i]->strings.id, o->id) == 0)
			return fail(ctx, MOGBUS_ERR_INVALID, "a server with id '%s' already exists", o->id);
	}
	o->id = copy_string(ctx, st->id, sizeof(st->id), o->id, "server id", &ok);
	if (mode_is(o->mode, MODE_SERIAL) &&
	    (!o->path || !o->path[0]))
	{
		return fail(ctx, MOGBUS_ERR_INVALID, "this mode needs a device path");
	}
	if (mode_is(o->mode, MODE_FD) && o->fd < 0)
	{
		return fail(ctx, MOGBUS_ERR_INVALID, "this mode needs an open fd");
	}
	if (o->show_registers_ms != 0 &&
	    (o->show_registers_ms < 10 || o->show_registers_ms > 60000))
	{
		return fail(ctx, MOGBUS_ERR_INVALID, "show_registers_ms must be 0 or 10 to 60000");
	}
	if (o->char_timing &&
	    !(mode_is(o->mode, MODE_RTU) && mode_is(o->mode, MODE_STREAM)))
		return fail(ctx, MOGBUS_ERR_INVALID, "char_timing is only valid in the RTU serial modes");
	if (o->char_timing &&
	    o->baud == 0 &&
	    o->mode != MOGBUS_MODE_RTU_DEVICE)
		return fail(ctx, MOGBUS_ERR_INVALID, "char_timing needs a baud rate");
	if (o->rs485.mode != RS485_OFF &&
	    (o->mode != MOGBUS_MODE_RTU_DEVICE &&
	     o->mode != MOGBUS_MODE_ASCII_DEVICE))
		return fail(ctx, MOGBUS_ERR_INVALID, "rs485 is only valid in the rtu-device and ascii-device modes");
	if (!os_rs485_valid(&o->rs485))
		return fail(ctx, MOGBUS_ERR_INVALID, "invalid RS-485 settings (rs485 off, kernel or rts, RTS delays 0 to 100000 microseconds, set_rts only with rts)");
	if ((o->data_bits != 7 && o->data_bits != 8) ||
	    (o->stop_bits != 1 && o->stop_bits != 2) ||
	    (unsigned)o->parity > PARITY_SPACE)
	{
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "serial line needs 7 or 8 data bits, 1 or 2 stop bits and a valid parity");
	}

	o->bind_address = copy_string(ctx, st->bind, sizeof(st->bind), o->bind_address, "bind address", &ok);
	o->http_bind_address = copy_string(ctx, st->http_bind, sizeof(st->http_bind), o->http_bind_address,
					   "HTTP bind address", &ok);
	/* Names are resolved here so a typo fails with its own message; the transport resolves again to bind. */
	for (u32 i = 0; i < 2 && ok; i++)
	{
		const char*	host = i == 0 ? o->bind_address : o->http_bind_address;
		os_addr_t	addr;

		if (host &&
		    i == 0 &&
		    mode_is(o->mode, MODE_STREAM))
			continue;
		if (host &&
		    !os_ip_is_literal(host) &&
		    (!os_host_name_valid(host) ||
		     os_resolve(host, 0, false, &addr, 1) == 0))
		{
			return fail(ctx, MOGBUS_ERR_INVALID, "%sbind address '%s' is not an IP address and does not resolve to one",
				    i == 0 ? "" : "HTTP ", host);
		}
	}
	if (o->http_allowed_hosts && !net_obs_hosts_valid(o->http_allowed_hosts))
	{
		return fail(ctx, MOGBUS_ERR_INVALID, "HTTP allowed hosts must be at most %d comma-separated host names "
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
		return MOGBUS_ERR_INVALID;
	if (o->tls_enabled)
	{
		net_tls_ctx_t	tls;

		if (!server_check_tls(o, &tls))
			return fail(ctx, MOGBUS_ERR_LISTEN, "%s", tls.error);
	}
	return MOGBUS_OK;
}

/** @brief A string option as the public struct shows it: NULL when unset or empty. */
static inline const char*
nonempty(const char* text)
{
	return text && text[0] ? text : NULL;
}

/** @brief Internal server options as the public struct (strings borrowed from @p o). */
static mogbus_server_options_t
options_to_public(const server_options_t* o)
{
	return (mogbus_server_options_t){
		.id                             = o->id,
		.show_registers_ms              = o->show_registers_ms,
		.mode                           = o->mode,
		.bind_address                   = o->bind_address,
		.port                           = o->port,
		.http_bind_address              = o->http_bind_address,
		.http_port                      = o->http_port,
		.http_control                   = o->http_control,
		.http_ui                        = o->http_ui,
		.http_allowed_hosts             = o->http_allowed_hosts,
		.path                           = nonempty(o->path),
		.fd                             = -1,
		.seed                           = o->seed,
		.idle_timeout_ms                = o->idle_timeout_ms,
		.frame_gap_ms                   = o->frame_gap_ms,
		.baud                           = o->baud,
		.strict_t15                     = o->strict_t15,
		.char_timing                    = o->char_timing,
		.broadcast_execute              = o->broadcast_execute,
		.data_bits                      = o->data_bits,
		.parity                         = (mogbus_parity_t)o->parity,
		.stop_bits                      = o->stop_bits,
		.rs485                          = rs485_to_public(&o->rs485),
		.tls_enabled                    = o->tls_enabled,
		.tls_handshake_timeout_ms       = o->tls_handshake_timeout_ms,
		.tls_certificate                = nonempty(o->tls.certificate),
		.tls_private_key                = nonempty(o->tls.private_key),
		.tls_ca_certificate             = o->tls.ca_certificate,
		.tls_require_client_certificate = o->tls.require_client_certificate,
		.tls_min_version                = (mogbus_tls_version_t)o->tls.min_version,
		.tls_ciphers_1_2                = o->tls.tls1_2_ciphers,
		.tls_ciphersuites_1_3           = o->tls.tls1_3_ciphersuites,
	};
}

/** @brief Common tail of both create functions; the failure message is left in the context. */
static mogbus_result_t
create_server(mogbus_t* ctx, server_options_t o, mogbus_server_t** out)
{
	mogbus_server_t*	s     = NULL;
	mogbus_result_t		error = MOGBUS_OK;
	mogbus_result_t		rc    = MOGBUS_OK;

	*out = NULL;
	for (u32 i = 0; i < MOGBUS_MAX_SERVERS && !s; i++)
	{
		if (!ctx->servers[i])
			ctx->servers[i] = ARENA_PUSH_ARRAY_ALIGNED(ctx->arena, mogbus_server_t, 1, 16);
		if (ctx->servers[i] && !ctx->servers[i]->in_use)
			s = ctx->servers[i];
		else if (!ctx->servers[i])
			return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory while creating a server");
	}
	if (!s)
		return fail(ctx, MOGBUS_ERR_INVALID, "too many servers (max %d per context)", MOGBUS_MAX_SERVERS);

	error = validate_options(ctx, &o, &s->strings, s->devices, &s->device_count);
	if (error != MOGBUS_OK)
	{
		/* A server that fails on TLS has always logged it; keep that for log readers. */
		if (error == MOGBUS_ERR_LISTEN)
			LOG_WARN("cannot configure TLS: %s", ctx->error);
		return error;
	}

	if (o.show_registers_ms &&
	    !view_open(&ctx->view, ctx->arena, o.show_registers_ms))
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory opening the register view");

	o.devices      = s->devices;
	o.device_count = s->device_count;
	rc = server_init(&s->server, &o);
	switch (rc)
	{
	case MOGBUS_OK: { } break;
	case MOGBUS_ERR_SERIAL:
	{
		return fail(ctx, rc, o.rs485.mode == RS485_RTS ?
			    "cannot open the serial device, or RS-485 RTS control was refused (see the log)" :
			    o.rs485.mode != RS485_OFF ?
			    "cannot open the serial device, or its driver refused RS-485 mode (see the log)" :
			    "cannot open the serial device or PTY");
	} break;
	case MOGBUS_ERR_LISTEN:
	{
		return fail(ctx, rc, "cannot listen on %s:%u (address in use, invalid, or TLS setup failed)",
			    o.bind_address ? o.bind_address : "", o.port);
	} break;
	default: { return fail(ctx, rc, "cannot start the %s server", mogbus_mode_name(o.mode)); } break;
	}
	s->ctx        = ctx;
	s->options    = o;
	s->server.obs.lock = &ctx->lock;
	s->server.obs.wait_hook = remote_hub_wait_hook(&ctx->remotes);
	s->in_use     = true;
	s->frame_fn   = NULL;
	s->frame_user = NULL;
	s->conn_fn    = NULL;
	s->conn_user  = NULL;
	*out = s;
	return MOGBUS_OK;
}

/** @brief Public options to internal ones; false and a failure in ctx for an enum out of range. */
static bool
options_from_public(mogbus_t* ctx, const mogbus_server_options_t* in, server_options_t* o)
{
	if (!in ||
	    (unsigned)in->mode >= MODE_COUNT ||
	    (unsigned)in->parity > MOGBUS_PARITY_SPACE ||
	    (unsigned)in->rs485.mode > MOGBUS_RS485_RTS ||
	    (unsigned)in->tls_min_version > MOGBUS_TLS_1_3)
	{
		fail(ctx, MOGBUS_ERR_INVALID, "invalid mode, parity, RS-485 mode or TLS version");
		return false;
	}
	*o = (server_options_t){
		.id                       = in->id,
		.show_registers_ms        = in->show_registers_ms,
		.mode                     = in->mode,
		.bind_address             = in->bind_address ? in->bind_address : "127.0.0.1",
		.http_bind_address        = in->http_bind_address,
		.http_port                = in->http_port,
		.http_control             = in->http_control,
		.http_ui                  = in->http_ui,
		.http_allowed_hosts       = in->http_allowed_hosts,
		.port                     = in->port,
		.path                     = in->path,
		.fd                       = in->fd,
		.seed                     = in->seed,
		.idle_timeout_ms          = in->idle_timeout_ms,
		.frame_gap_ms             = in->frame_gap_ms,
		.baud                     = in->baud,
		.strict_t15               = in->strict_t15,
		.char_timing              = in->char_timing,
		.broadcast_execute        = in->broadcast_execute,
		.data_bits                = in->data_bits,
		.parity                   = (parity_t)in->parity,
		.stop_bits                = in->stop_bits,
		.rs485                    = rs485_from_public(&in->rs485),
		.tls_enabled              = in->tls_enabled,
		.tls_handshake_timeout_ms = in->tls_handshake_timeout_ms,
		.tls = {
			.certificate                = in->tls_certificate,
			.private_key                = in->tls_private_key,
			.ca_certificate             = in->tls_ca_certificate,
			.require_client_certificate = in->tls_require_client_certificate,
			.min_version                = in->tls_min_version,
			.tls1_2_ciphers             = in->tls_ciphers_1_2,
			.tls1_3_ciphersuites        = in->tls_ciphersuites_1_3,
		},
	};
	return true;
}

mogbus_result_t
mogbus_server_create(mogbus_t* ctx, const mogbus_server_options_t* in, mogbus_server_t** out)
{
	server_options_t o;
	LOCK(ctx);

	*out = NULL;
	if (!options_from_public(ctx, in, &o))
		return MOGBUS_ERR_INVALID;
	return create_server(ctx, o, out);
}

mogbus_result_t
mogbus_server_check(mogbus_t* ctx, const mogbus_server_options_t* in)
{
	server_options_t	o;
	struct strings_t	strings;
	device_t*		devices[SERVER_MAX_DEVICES];
	u32			count;
	LOCK(ctx);

	if (!options_from_public(ctx, in, &o))
		return MOGBUS_ERR_INVALID;
	return validate_options(ctx, &o, &strings, devices, &count);
}

#if WITH_CONFIG
size_t
mogbus_config_server_count(const mogbus_t* ctx)
{
	LOCK(ctx);
	return ctx->has_config ? ctx->config.server_count : 0;
}

mogbus_result_t
mogbus_server_create_from_config_at(mogbus_t* ctx, size_t index, mogbus_server_t** out)
{
	LOCK(ctx);
	*out = NULL;
	if (!ctx->has_config)
		return fail(ctx, MOGBUS_ERR_INVALID, "no config loaded; call mogbus_load_config first");
	if (index >= ctx->config.server_count)
		return fail(ctx, MOGBUS_ERR_INVALID, "the config has %u server%s, no server %zu",
			    ctx->config.server_count, ctx->config.server_count == 1 ? "" : "s", index);
	return create_server(ctx, server_options_from_config(&ctx->config, (u32)index), out);
}

mogbus_result_t
mogbus_server_create_from_config(mogbus_t* ctx, mogbus_server_t** out)
{
	LOCK(ctx);
	return mogbus_server_create_from_config_at(ctx, 0, out);
}

mogbus_result_t
mogbus_config_server_options_at(mogbus_t* ctx, size_t index, mogbus_server_options_t* out)
{
	server_options_t	o;
	LOCK(ctx);

	if (!ctx->has_config)
		return fail(ctx, MOGBUS_ERR_INVALID, "no config loaded; call mogbus_load_config first");
	if (index >= ctx->config.server_count)
		return fail(ctx, MOGBUS_ERR_INVALID, "the config has %u server%s, no server %zu",
			    ctx->config.server_count, ctx->config.server_count == 1 ? "" : "s", index);
	o = server_options_from_config(&ctx->config, (u32)index);
	*out = options_to_public(&o);
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_config_server_options(mogbus_t* ctx, mogbus_server_options_t* out)
{
	LOCK(ctx);
	return mogbus_config_server_options_at(ctx, 0, out);
}
#else
size_t
mogbus_config_server_count(const mogbus_t* ctx)
{
	LOCK(ctx);
	(void)ctx;
	return 0;
}

mogbus_result_t
mogbus_server_create_from_config_at(mogbus_t* ctx, size_t index, mogbus_server_t** out)
{
	LOCK(ctx);
	(void)index;
	*out = NULL;
	return fail(ctx, MOGBUS_ERR_UNSUPPORTED, "built without config support");
}

mogbus_result_t
mogbus_server_create_from_config(mogbus_t* ctx, mogbus_server_t** out)
{
	LOCK(ctx);
	return mogbus_server_create_from_config_at(ctx, 0, out);
}

mogbus_result_t
mogbus_config_server_options_at(mogbus_t* ctx, size_t index, mogbus_server_options_t* out)
{
	LOCK(ctx);
	(void)index;
	(void)out;
	return fail(ctx, MOGBUS_ERR_UNSUPPORTED, "built without config support");
}

mogbus_result_t
mogbus_config_server_options(mogbus_t* ctx, mogbus_server_options_t* out)
{
	LOCK(ctx);
	return mogbus_config_server_options_at(ctx, 0, out);
}
#endif

int
mogbus_server_step(mogbus_server_t* server, int max_wait_ms)
{
	LOCK(server ? server->ctx : NULL);
	return server_step(&server->server, max_wait_ms);
}

/**
 * @brief Runs the gather phase of a group step for `servers` and copies the wait table out.
 *
 * Returns MOGBUS_ERR_INVALID (nothing copied) if `cap` is too small. The timeout is 0 when a
 * gathered step already reports done/error (stop requested), so the host steps at once.
 */
static mogbus_result_t
poll_fds_of(mogbus_t* ctx, server_t* const* servers, u32 n, mogbus_poll_fd_t* out, size_t cap,
	    size_t* count, int* timeout_ms)
{
	net_poll_group_t*	group = &ctx->group;
	u32			live  = 0;
	bool			ready = false;

	group->phase      = NET_POLL_GATHER;
	group->count      = 0;
	group->timeout_ms = -1;
	for (u32 i = 0; i < n; i++)
	{
		server_t* s = servers[i];

		if (!s ||
		    s->done)
			continue;
		s->obs.group = group;
		if (server_step(s, -1) == MOGBUS_STEP_CONTINUE)
			live++;
		else
			ready = true;
		s->obs.group = NULL;
	}
	*count      = group->count;
	*timeout_ms = (ready || !live) ? 0 : (group->timeout_ms < 0 || group->timeout_ms > 1000) ? 1000 : group->timeout_ms;
	if (group->count > cap)
		return fail(ctx, MOGBUS_ERR_INVALID, "poll table needs %u entries, got room for %zu", group->count, cap);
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
		out[(*count)++] = (mogbus_poll_fd_t){
			.fd     = (uint64_t)e->fd,
			.events = ((e->events & OS_WAIT_IN) ? MOGBUS_POLL_IN : 0) |
				  ((e->events & OS_WAIT_OUT) ? MOGBUS_POLL_OUT : 0),
		};
	}
	return MOGBUS_OK;
}

mogbus_result_t
mogbus_server_poll_fds(mogbus_server_t* server, mogbus_poll_fd_t* out, size_t cap, size_t* count,
		       int* timeout_ms)
{
	server_t*	one;
	LOCK(server ? server->ctx : NULL);

	if (!server ||
	    !server->in_use ||
	    !count ||
	    !timeout_ms ||
	    (!out && cap))
		return MOGBUS_ERR_INVALID;
	one = &server->server;
	return poll_fds_of(server->ctx, &one, 1, out, cap, count, timeout_ms);
}

mogbus_result_t
mogbus_poll_fds(mogbus_t* ctx, mogbus_poll_fd_t* out, size_t cap, size_t* count, int* timeout_ms)
{
	server_t*	servers[MOGBUS_MAX_SERVERS] = { NULL };
	mogbus_result_t	rc;
	LOCK(ctx);

	if (!ctx ||
	    !count ||
	    !timeout_ms ||
	    (!out && cap))
		return MOGBUS_ERR_INVALID;
	for (u32 i = 0; i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] &&
		    ctx->servers[i]->in_use)
			servers[i] = &ctx->servers[i]->server;
	}
	rc = poll_fds_of(ctx, servers, MOGBUS_MAX_SERVERS, out, cap, count, timeout_ms);
	if (rc == MOGBUS_OK &&
	    ctx->view.interval_ms)
	{
		u32 due = view_wait_ms(&ctx->view, os_now_ms());

		if ((u32)*timeout_ms > due)
			*timeout_ms = (int)due;
	}
	return rc;
}

void
mogbus_server_stop(mogbus_server_t* server)
{
	server_stop(&server->server);
}

void
mogbus_stop(mogbus_t* ctx)
{
	for (u32 i = 0; i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] &&
		    ctx->servers[i]->in_use)
			server_stop(&ctx->servers[i]->server);
	}
}

static mogbus_server_t* volatile* g_stop_slot;
static mogbus_t* volatile* g_stop_ctx_slot;

static inline void
stop_from_signal(void)
{
	mogbus_server_t*	server = g_stop_slot ? *g_stop_slot : NULL;
	mogbus_t*		ctx    = g_stop_ctx_slot ? *g_stop_ctx_slot : NULL;

	if (server)
		mogbus_server_stop(server);
	if (ctx)
		mogbus_stop(ctx);
}

void
mogbus_stop_on_signals(mogbus_server_t* volatile* slot)
{
	g_stop_slot = slot;
	os_console_on_stop(stop_from_signal);
}

void
mogbus_stop_context_on_signals(mogbus_t* volatile* slot)
{
	g_stop_ctx_slot = slot;
	os_console_on_stop(stop_from_signal);
}

int
mogbus_step(mogbus_t* ctx, int max_wait_ms)
{
	server_t*	servers[MOGBUS_MAX_SERVERS] = { NULL };
	int		rc;
	LOCK(ctx);

	for (u32 i = 0; i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] &&
		    ctx->servers[i]->in_use)
			servers[i] = &ctx->servers[i]->server;
	}
	if (ctx->view.interval_ms)
	{
		u32 due = view_wait_ms(&ctx->view, os_now_ms());

		if (max_wait_ms < 0 ||
		    (u32)max_wait_ms > due)
			max_wait_ms = due > 60000 ? 60000 : (int)due;
	}
	rc = server_group_step(servers, MOGBUS_MAX_SERVERS, &ctx->group, max_wait_ms);
	view_update(&ctx->view, ctx->devices, ctx->device_count, os_now_ms());
	return rc;
}

int
mogbus_run(mogbus_t* ctx)
{
	int rc;

	/* One locked step at a time: the lock is free between steps for other threads. */
	while ((rc = mogbus_step(ctx, -1)) == MOGBUS_STEP_CONTINUE)
		;
	LOCK(ctx);
	for (u32 i = 0; i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] &&
		    ctx->servers[i]->in_use)
			server_close(&ctx->servers[i]->server);
	}
	view_close(&ctx->view);
	return rc == MOGBUS_STEP_ERROR ? 1 : 0;
}

int
mogbus_server_run(mogbus_server_t* server)
{
	int rc;

	while ((rc = mogbus_server_step(server, -1)) == MOGBUS_STEP_CONTINUE)
		;
	{
		LOCK(server->ctx);
		server_close(&server->server);
	}
	return rc == MOGBUS_STEP_ERROR ? 1 : 0;
}

void
mogbus_server_close(mogbus_server_t* server)
{
	LOCK(server ? server->ctx : NULL);
	if (!server || !server->in_use)
		return;
	server_close(&server->server);
	server->in_use = false;
}

/** @brief Adapts the net-layer frame hook to the public one. */
static u32
frame_trampoline(void* user, net_frame_dir_t dir, const char* peer, u8* data, u32 len, u32 capacity)
{
	mogbus_server_t*	server = user;
	mogbus_frame_t		frame  = {
		.direction = dir == NET_FRAME_SENT ? MOGBUS_FRAME_SENT : MOGBUS_FRAME_RECEIVED,
		.mode      = server->server.mode,
		.peer      = peer ? peer : "",
		.data      = data,
		.len       = len,
		.capacity  = capacity,
	};
	size_t			out    = server->frame_fn(server->frame_user, server, &frame);

	return out > capacity ? capacity + 1 : (u32)out;
}

mogbus_result_t
mogbus_server_set_frame_hook(mogbus_server_t* server, mogbus_frame_fn fn, void* user)
{
	LOCK(server ? server->ctx : NULL);
	if (!server ||
	    !server->in_use)
		return fail(server ? server->ctx : NULL, MOGBUS_ERR_INVALID, "a running server is required");
	server->frame_fn          = fn;
	server->frame_user        = user;
	server->server.obs.frame_fn   = fn ? frame_trampoline : NULL;
	server->server.obs.frame_user = server;
	return MOGBUS_OK;
}

/** @brief Adapts the net-layer connection hook to the public one. */
static void
conn_trampoline(void* user, u64 id, const char* peer, net_close_reason_t reason)
{
	mogbus_server_t*	server = user;
	mogbus_connection_t	event  = {
		.connected = reason == NET_CLOSE_NONE,
		.id        = id,
		.mode      = server->server.mode,
		.peer      = peer,
		.reason    = (mogbus_close_reason_t)reason,
	};

	server->conn_fn(server->conn_user, server, &event);
}

mogbus_result_t
mogbus_server_set_connection_hook(mogbus_server_t* server, mogbus_connection_fn fn, void* user)
{
	LOCK(server ? server->ctx : NULL);
	if (!server ||
	    !server->in_use)
		return fail(server ? server->ctx : NULL, MOGBUS_ERR_INVALID, "a running server is required");
	server->conn_fn              = fn;
	server->conn_user            = user;
	server->server.obs.conn_fn   = fn ? conn_trampoline : NULL;
	server->server.obs.conn_user = server;
	return MOGBUS_OK;
}

const char*
mogbus_server_pty_name(const mogbus_server_t* server)
{
	LOCK(server ? server->ctx : NULL);
	return server_pty_name(&server->server);
}

mogbus_server_t*
mogbus_server_at(mogbus_t* ctx, size_t index)
{
	LOCK(ctx);
	for (u32 i = 0; ctx && i < MOGBUS_MAX_SERVERS; i++)
	{
		if (ctx->servers[i] &&
		    ctx->servers[i]->in_use &&
		    index-- == 0)
			return ctx->servers[i];
	}
	return NULL;
}

mogbus_result_t
mogbus_server_options(const mogbus_server_t* server, mogbus_server_options_t* out)
{
	if (!server ||
	    !out)
		return MOGBUS_ERR_INVALID;
	LOCK(server->ctx);
	*out = options_to_public(&server->options);
	return MOGBUS_OK;
}

/** @brief The log sink is process-wide, like util/log itself. */
static struct
{
	mogbus_log_fn	fn;
	void*		user;
} g_log_sink;

static inline void
log_trampoline(void* ctx, log_level_t level, const char* message)
{
	(void)ctx;
	g_log_sink.fn(g_log_sink.user, (mogbus_log_level_t)level, message);
}

void
mogbus_set_log_sink(mogbus_log_fn fn, void* user)
{
	g_log_sink.fn   = fn;
	g_log_sink.user = user;
	log_set_sink(fn ? log_trampoline : NULL, NULL);
}

void
mogbus_set_log_level(mogbus_log_level_t level)
{
	log_set_level((log_level_t)level);
}

void
mogbus_set_log_format(mogbus_log_format_t format)
{
	log_set_format((log_format_t)format);
}

size_t
mogbus_server_metrics(const mogbus_server_t* server, char* out, size_t size)
{
	LOCK(server ? server->ctx : NULL);
	if (!server ||
	    !server->in_use ||
	    !out ||
	    size == 0)
		return 0;
	return net_obs_render_metrics(&server->server.obs, out, size > UINT32_MAX ? UINT32_MAX : (u32)size);
}

/** @brief The host's callback and user pointer of one user-defined function code. */
struct function_hook_t
{
	mogbus_function_fn fn;
	void*		user;
};

static int
function_trampoline(void* user, device_t* dev, u8 unit, u8 code, const u8* data, u32 len,
		    u8* reply, u32 cap, u32* reply_len)
{
	const struct function_hook_t*	hook = user;
	size_t				out  = 0;
	int				result = hook->fn(hook->user, dev, unit, code, data, len,
							  reply, cap, &out);

	*reply_len = out > cap ? cap + 1 : (u32)out;
	return result;
}

mogbus_result_t
mogbus_device_add_function_code(mogbus_device_t* dev, uint8_t code, mogbus_function_fn fn, void* user)
{
	mogbus_t*		ctx  = dev ? dev->owner : NULL;
	struct function_hook_t*	hook = NULL;
	device_custom_fc_t	entry = { 0 };
	const char*		error = NULL;
	LOCK(ctx);

	if (!dev ||
	    !fn ||
	    code < 1 ||
	    code > 127 ||
	    modbus_fc_is_builtin(code))
		return fail(ctx, MOGBUS_ERR_INVALID,
			    "function code %u must be 1-127, not built in, and have a callback", code);
	if (dev->gateway)
		return fail(ctx, MOGBUS_ERR_INVALID, "device '%s' is a gateway, it has no function codes", dev->name);
	hook = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, struct function_hook_t, 1, _Alignof(struct function_hook_t));
	if (!hook)
		return fail(ctx, MOGBUS_ERR_NOMEM, "out of memory while adding the function code");
	hook->fn   = fn;
	hook->user = user;
	entry.code = code;
	entry.fn   = function_trampoline;
	entry.user = hook;
	error = device_add_custom_fc(dev, &entry);
	return error ? fail(ctx, MOGBUS_ERR_INVALID, "%s", error) : MOGBUS_OK;
}
