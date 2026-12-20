/**
 * @file
 * @brief What the files of the public C API share: the context and endpoint structs, LOCK() and
 *        the helpers they all use.
 *
 * Nothing outside src/api includes this.
 */
#ifndef API_ELK_INTERNAL_H
#define API_ELK_INTERNAL_H

#include "elk.h"
#include "api/remote.h"
#include "util/ids.h"
#include "util/name.h"
#include "util/name_map.h"
#include "util/rs485.h"
#include "build_config.h"
#include "client/client.h"
#include "device/action.h"
#include "device/device.h"
#include "device/point_options.h"
#include "modbus/pdu.h"
#include "net/net_link.h"
#include "net/net_obs.h"
#include "proto/proto_control.h"
#include "proto/rtu_framer.h"
#include "os/os_console.h"
#include "os/os_mutex.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "endpoint/endpoint.h"
#include "util/log.h"
#include "util/mqtt_wire.h"
#include "tui/tui.h"
#include "vlib/arena.h"
#include "vlib/macros.h"
#if WITH_CONFIG
#include "config/config.h"
#include "vlib/readfile.h"
#endif
#include <math.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

typedef struct api_endpoint_t api_endpoint_t;

/**
 * @brief An endpoint slot.
 *
 * Slots are reused after close because arena memory cannot be freed one by one. Strings of the
 * options are copied into `strings` (elk_endpoint_check() validates into a stack copy of the
 * same struct).
 */
struct api_endpoint_t
{
	endpoint_t	endpoint;
	elk_t*	ctx;
	bool		in_use;
	bool		remove_pending;	/**< the control API asked to remove it: it closes when the current step ends */
	device_t*	devices[ENDPOINT_MAX_DEVICES];	/**< the devices this endpoint serves, fixed at creation */
	u32		device_count;
	elk_frame_fn	frame_fn;	/**< frame hook of the host, or NULL */
	void*		frame_user;
	elk_connection_fn conn_fn;	/**< connection hook of the host, or NULL */
	void*		conn_user;
	endpoint_options_t options;	/**< as created; its strings point into `strings` */
	/** @brief Copies of the option strings, so they outlive the caller's buffers. */
	struct strings_t
	{
		char	id[ENDPOINT_ID_MAX];
		char	bind[ENDPOINT_BIND_MAX];
		char	http_bind[ENDPOINT_BIND_MAX];
		char	http_hosts[NET_OBS_HOSTS_MAX];
		char	path[ENDPOINT_PATH_MAX];
		char	certificate[ENDPOINT_TLS_PATH_MAX];
		char	private_key[ENDPOINT_TLS_PATH_MAX];
		char	ca_certificate[ENDPOINT_TLS_PATH_MAX];
		char	tls1_2_ciphers[ENDPOINT_TLS_CIPHER_MAX];
		char	tls1_3_ciphersuites[ENDPOINT_TLS_CIPHER_MAX];
		char	mqtt_username[ELK_MAX_MQTT_CREDENTIAL + 1];
		char	mqtt_password[ELK_MAX_MQTT_CREDENTIAL + 1];
	} strings;
};

/** @brief State of one context: its arena, devices and endpoint slots. */
struct elk_t
{
	arena_t*	arena;
	net_poll_group_t group;		/**< scratch of the shared wait of elk_step() */
	tui_t		tui;		/**< live register TUI, open while an endpoint asked for it */
	health_sink_t	health_sink;	/**< the state hook of the host, see elk_set_state_hook() */
	remote_hub_t	remotes;	/**< PLCs the context is the master of, see elk_add_remote() */
	device_t*	devices[ENDPOINT_MAX_DEVICES];
	u32		device_count;
	name_map*	device_names;	/**< name of each device -> its index in `devices`; see device_adopt() */
	device_t*	spare[ENDPOINT_MAX_DEVICES];	/**< removed devices, taken again by elk_add_device() (the arena cannot free them) */
	u32		spare_count;
	os_stop_flag_t	stopped;	/**< elk_stop() was called: the next elk_step() reports done and clears it */
	api_endpoint_t* endpoints[ELK_MAX_ENDPOINTS];
	proto_control_ops_t control_ops;	/**< what the HTTP control API of an endpoint may change here, see api_control_ops_init() */
	char		error[1024];	/**< message of the last failed call; empty if none */
	os_mutex_t	lock;		/**< recursive; held by every call that touches the context, released while a step waits */
};

/** @brief Maps the layer-neutral access of the device layer onto the public elk_access_t. */
static inline elk_access_t
access_to_public(const device_access_t* in)
{
	elk_access_t out = {
		.kind          = in->write ? ELK_ACCESS_WRITE : ELK_ACCESS_READ,
		.target        = (elk_access_target_t)in->target,
		.function_code = in->function_code,
		.protocol      = in->protocol == ACCESS_MQTT ? ELK_PROTOCOL_MQTT : ELK_PROTOCOL_MODBUS,
	};

	switch (in->target)
	{
	case ACCESS_TABLE: {
		out.payload.table.space   = (elk_modbus_space_t)in->space;
		out.payload.table.address = in->address;
		out.payload.table.count   = in->count;
		out.payload.table.values  = in->values;
	} break;
	case ACCESS_FILE_RECORD: {
		out.payload.file_record.file   = in->file_no;
		out.payload.file_record.record = in->address;
		out.payload.file_record.count  = in->count;
		out.payload.file_record.values = in->values;
	} break;
	case ACCESS_FIFO: {
		out.payload.fifo.address = in->address;
	} break;
	case ACCESS_CANOPEN: {
		out.payload.canopen.node     = in->node_id;
		out.payload.canopen.index    = in->index;
		out.payload.canopen.subindex = in->subindex;
		out.payload.canopen.offset   = in->address;
		out.payload.canopen.count    = in->count;
		out.payload.canopen.data     = in->data;
		out.payload.canopen.data_size = in->data_size;
	} break;
	default: {
		INVALID_CODE_PATH;
	} break;
	}
	return out;
}

/** @brief Locks a context (NULL is a no-op) and hands it back, for LOCK(). */
static inline elk_t*
lock_ctx(const elk_t* ctx)
{
	if (ctx)
		os_mutex_lock(&((elk_t*)ctx)->lock);
	return (elk_t*)ctx;
}

static inline void
unlock_ctx(elk_t** held)
{
	if (*held)
		os_mutex_unlock(&(*held)->lock);
}

/** @brief Holds the context lock until the end of the enclosing function, whatever way it returns. */
#define LOCK(ctx)	elk_t* lock_guard_ __attribute__((cleanup(unlock_ctx))) = lock_ctx(ctx)

/**
 * @brief Adds a device with only a name and ids to the context, the first step of elk_add_device().
 *
 * Fails like elk_add_device() does for the name and ids; the device has no points or other content.
 */
elk_result_t	device_add_empty(elk_t* ctx, const char* name, const elk_id_t* ids, size_t count);

/** @brief Sets the member of @p out that matches @p type to the number @p n, saturating 64-bit integers. */
void		scalar_from_number(value_type_t type, f64 n, elk_scalar_t* out);

/** @brief Fills ctx->control_ops, which every endpoint of the context hands to its control API. */
void		api_control_ops_init(elk_t* ctx);

static inline device_t*
find_device(const elk_t* ctx, u8 unit)
{
	for (u32 i = 0; i < ctx->device_count; i++)
	{
		if (ctx->devices[i]->has_unit_id &&
		    ctx->devices[i]->unit_id == unit)
			return ctx->devices[i];
	}
	return NULL;
}

/** @brief Text for people about where a remote is, e.g. "tcp 127.0.0.1:4242". */
static inline void
describe_endpoint(const elk_client_options_t* o, char* out, size_t size)
{
	transport_t		transport = XPORT_TCP;
	const elk_link_options_t* link = &o->link;

	(void)transport_from_pair(link->kind, o->framing, &transport);
	switch (link->kind)
	{
	case ELK_LINK_SERIAL: { snprintf(out, size, "%s %s", transport_name(transport), link->serial.path ? link->serial.path : ""); } break;
	case ELK_LINK_UDP: { snprintf(out, size, "%s %s:%u", transport_name(transport),
				      link->udp.address ? link->udp.address : "127.0.0.1", link->udp.port); } break;
	default: { snprintf(out, size, "%s%s %s:%u", transport_name(transport), link->tcp.tls.enabled ? "+tls" : "",
			    link->tcp.address ? link->tcp.address : "127.0.0.1", link->tcp.port); } break;
	}
}

elk_result_t	entry_fail(elk_t* ctx, elk_result_t code, const char* where);
elk_result_t	remote_open(elk_t* ctx, const char* name, const elk_client_options_t* options,
				    const elk_id_t* device, elk_client_t** out);
elk_result_t	remote_commit(elk_t* ctx, const char* name, const elk_client_options_t* options,
				      const elk_id_t* device, elk_client_t* client);

/** @brief The live endpoint of @p ctx with id @p name, or NULL. Takes no lock. */
static inline api_endpoint_t*
find_endpoint_named(const elk_t* ctx, const char* name)
{
	for (u32 i = 0; ctx && name && i < ELK_MAX_ENDPOINTS; i++)
	{
		if (ctx->endpoints[i] &&
		    ctx->endpoints[i]->in_use &&
		    strcmp(ctx->endpoints[i]->strings.id, name) == 0)
			return ctx->endpoints[i];
	}
	return NULL;
}

/**
 * @brief device_endpoint_fn of a context: false for a live MQTT endpoint, which does not address its devices
 *        by unit id; true for every other name (an endpoint that is not created yet is assumed to be Modbus).
 */
static inline bool
endpoint_uses_units(void* ctx, const char* id)
{
	const api_endpoint_t*	endpoint = find_endpoint_named(ctx, id);

	return !endpoint ||
	       endpoint->options.transport != XPORT_MQTT;
}

/** @brief The device of @p ctx called @p name, or NULL. */
static inline device_t*
find_device_named(const elk_t* ctx, const char* name)
{
	const u32*	index = name ? name_map_get(ctx->device_names, name) : NULL;

	return index ? ctx->devices[*index] : NULL;
}

/* Makes @p dev a device of @p ctx: elk_add_device() and elk_load_config() both end here. */
static inline void
device_adopt(elk_t* ctx, device_t* dev)
{
	dev->owner      = ctx;
	dev->remote_ops = &ctx->remotes.ops;
	name_map_put(ctx->device_names, dev->name, ctx->device_count);
	ctx->devices[ctx->device_count++] = dev;
}

/** @brief Records a failure message in the context and returns the code, so callers can `return fail(...)`. */
elk_result_t	fail(elk_t* ctx, elk_result_t code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

/** @brief Maps a public endpoint fault and checks it against the transport of the endpoint. */
elk_result_t	endpoint_fault_from_public(elk_t* ctx, transport_t transport,
					   const elk_fault_t* in, fault_kind_t* kind, fault_t* fault);

/**
 * @brief Maps a public fault kind onto the internal kind; @p mode receives the corrupt mode
 *        (FAULT_CORRUPT_NONE for the kinds that are not corrupt).
 */
static inline fault_kind_t
fault_kind_from_public(elk_fault_kind_t kind, fault_corrupt_mode_t* mode)
{
	*mode = FAULT_CORRUPT_NONE;
	switch (kind)
	{
	case ELK_FAULT_DELAY:			{ return FAULT_DELAY; }
	case ELK_FAULT_DROP:			{ return FAULT_DROP; }
	case ELK_FAULT_ERROR:			{ return FAULT_ERROR; }
	case ELK_FAULT_CORRUPT_PDU:		{ *mode = FAULT_CORRUPT_PDU; return FAULT_CORRUPT; }
	case ELK_FAULT_CORRUPT_REGISTER:	{ *mode = FAULT_CORRUPT_REGISTER; return FAULT_CORRUPT; }
	case ELK_FAULT_CORRUPT_CHECKSUM:	{ *mode = FAULT_CORRUPT_CHECKSUM; return FAULT_CORRUPT; }
	case ELK_FAULT_DISCONNECT:		{ return FAULT_DISCONNECT; }
	case ELK_FAULT_RESTART:			{ return FAULT_RESTART; }
	case ELK_FAULT_SENSOR_DISCONNECT:	{ return FAULT_SENSOR_DISCONNECT; }
	case ELK_FAULT_KIND_COUNT:		{ return FAULT_KIND_COUNT; }
	default:				{ return FAULT_KIND_COUNT; }
	}
}

/** @brief Maps an internal fault (its kind and corrupt mode) onto the public kind. */
static inline elk_fault_kind_t
fault_kind_to_public(fault_kind_t kind, fault_corrupt_mode_t mode)
{
	switch (kind)
	{
	case FAULT_DELAY:		{ return ELK_FAULT_DELAY; }
	case FAULT_DROP:		{ return ELK_FAULT_DROP; }
	case FAULT_ERROR:		{ return ELK_FAULT_ERROR; }
	case FAULT_CORRUPT:
	{
		return mode == FAULT_CORRUPT_REGISTER ? ELK_FAULT_CORRUPT_REGISTER :
		       mode == FAULT_CORRUPT_CHECKSUM ? ELK_FAULT_CORRUPT_CHECKSUM :
		       ELK_FAULT_CORRUPT_PDU;
	}
	case FAULT_DISCONNECT:		{ return ELK_FAULT_DISCONNECT; }
	case FAULT_RESTART:		{ return ELK_FAULT_RESTART; }
	case FAULT_SENSOR_DISCONNECT:	{ return ELK_FAULT_SENSOR_DISCONNECT; }
	default:			{ return ELK_FAULT_KIND_COUNT; }
	}
}

/** @brief Maps a stored fault onto the public struct (`code` 0 and `percent` 0 with a schedule). */
elk_fault_t	fault_to_public(fault_kind_t kind, const fault_t* fault);

/**
 * @brief Installs a custom fault whose body is config text; `fault` is everything but the handler.
 *
 * Called by elk_set_custom_fault() for a fault with `script`. Fails with ELK_ERR_UNSUPPORTED when
 * built without config support, and with ELK_ERR_INVALID and the position in the text otherwise.
 */
elk_result_t	api_script_fault(elk_t* ctx, device_t* dev, const fault_custom_t* fault, const char* run,
				 const char* other);

/** @brief Adds a function whose cases are config text; the name and code are already checked. See api_script_fault(). */
elk_result_t	api_script_function(elk_t* ctx, device_t* dev, const elk_function_t* function);

/** @brief What elk_device_info() reports of @p dev except its gateway remote, which only a context knows. */
void		api_device_info(const device_t* dev, elk_device_info_t* out);

/** @brief What elk_point_info() reports of point @p index of @p dev. */
void		api_point_info(const device_t* dev, u32 index, elk_point_info_t* info);

/** @brief What elk_custom_fault_info() reports of @p fault, a custom fault of @p dev. */
void		api_custom_fault_info(const device_t* dev, const fault_custom_t* fault, elk_custom_fault_t* out);

/**
 * @brief Describes the faults stored in `set` as public faults, in the context arena; `*out` is NULL when there are none.
 *
 * The corrupt kinds share one slot, so each comes out once, as the public kind its mode names.
 */
elk_result_t	api_export_faults(elk_t* ctx, const fault_set_t* set, const elk_fault_t** out, u32* count);

/**
 * @brief Describes a device of the context as an elk_device_t that elk_build() builds again.
 *
 * What elk_load_config() hands back: the points as elk_point_info() reports them, the faults, the
 * data tables, and the scripts as the config text they were compiled from. The strings and arrays
 * are borrowed from the device and the context arena, and stay until elk_destroy(). A function or
 * custom fault a program gave a callback to has no text and is left out.
 */
elk_result_t	api_export_device(elk_t* ctx, const device_t* dev, const elk_remote_t* remotes, u32 remote_count,
				  elk_device_t* out);

/** @brief Creates a context whose arena reserves @p reserve bytes. */
elk_result_t	context_create(elk_t** out, u32 reserve);

#endif
