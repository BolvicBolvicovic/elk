/**
 * @file
 * @brief Runtime control API behind the HTTP endpoint: `/api/...` reads and writes device
 *        tables and sets or clears faults while the server runs.
 *
 * Runs on the server thread inside net_poll(), so it needs no locking. JSON in and out, no
 * allocation. Opt-in with `(http (control on))`.
 */
#ifndef PROTO_CONTROL_H
#define PROTO_CONTROL_H

#include "device/device.h"
#include "device/fault.h"
#include "net/net_link.h"
#include "net/net_obs.h"
#include "proto/proto_obs.h"

typedef struct proto_control_t proto_control_t;
typedef struct proto_control_ops_t proto_control_ops_t;
typedef struct proto_control_point_t proto_control_point_t;
typedef struct proto_control_link_t proto_control_link_t;
typedef enum proto_control_object_t proto_control_object_t;

/** @brief The Modbus objects of a device a control request adds or removes. */
enum proto_control_object_t
{
	PROTO_OBJECT_FIFO,	/**< a FIFO queue: `a` is its address */
	PROTO_OBJECT_FILE,	/**< a range of file records: `a` is the file, `b` the first record */
	PROTO_OBJECT_CANOPEN,	/**< a CANopen object: `a` is the node, `b` the index, `c` the subindex; the values are bytes */
};
typedef enum proto_control_endpoint_t proto_control_endpoint_t;

/** @brief Where an endpoint or a remote is, as a control request describes it: a network link only. */
struct proto_control_link_t
{
	const char*	name;
	bool		udp;		/**< UDP instead of TCP */
	u32		framing;	/**< 0 mbap, 1 rtu, 2 ascii, 3 mqtt (an endpoint only) */
	const char*	host;		/**< an IP address; NULL: the default (127.0.0.1) */
	u32		port;		/**< 0: the default */
	u32		unit;		/**< a remote: the unit id of its device */
};

/** @brief How a name relates to the endpoint that is answering a request. */
enum proto_control_endpoint_t
{
	PROTO_ENDPOINT_NONE,	/**< no endpoint has the name */
	PROTO_ENDPOINT_OTHER,	/**< another endpoint of the context */
	PROTO_ENDPOINT_SELF,	/**< the endpoint answering the request */
};

/** @brief A point as a control request describes it: a static value, optionally in a range. */
struct proto_control_point_t
{
	const char*	name;
	space_kind_t	space;		/**< SPACE_NONE: unmapped */
	u32		address;
	value_type_t	type;		/**< any but VT_STRING */
	f64		value;		/**< the start value; for a ranged point inside min..max */
	bool		ranged;
	f64		min;
	f64		max;
	const char*	unit;		/**< NULL: none */
};

/**
 * @brief What the control API asks of the context that owns the endpoint; the api layer fills it in.
 *
 * The control API sits below the api layer, so changes to what the context holds (devices and
 * what they serve) go through these callbacks. Each runs on the server thread with the context
 * locked and returns false when the context refused the change; error() says why. Devices are
 * named by Modbus unit id, as in the URLs.
 */
struct proto_control_ops_t
{
	void*		user;							/**< passed back to every callback */
	bool		(*has_unit)(void* user, u32 unit);			/**< a device of the context has this unit id */
	device_t*	(*find_device)(void* user, u32 unit);			/**< that device, or NULL; reads use it for a device no endpoint serves */
	bool		(*add_device)(void* user, u32 unit, const char* name);	/**< a device with that unit id and name (NULL: "unit-N") */
	bool		(*remove_device)(void* user, u32 unit);
	bool		(*serve_by)(void* user, u32 unit, const char* endpoint, bool serve);	/**< assigns the device to, or takes it off, the endpoint */
	bool		(*add_point)(void* user, u32 unit, const proto_control_point_t* point);
	bool		(*remove_point)(void* user, u32 unit, const char* name);
	bool		(*add_function)(void* user, u32 unit, const char* name, u32 code, const char* cases);
	bool		(*remove_function)(void* user, u32 unit, const char* name);
	proto_control_endpoint_t (*endpoint_state)(void* user, const net_obs_t* from, const char* name);
	bool		(*add_endpoint)(void* user, const proto_control_link_t* link);
	bool		(*remove_endpoint)(void* user, const char* name);	/**< closes it once the current step ends */
	bool		(*has_remote)(void* user, const char* name);
	bool		(*add_remote)(void* user, const proto_control_link_t* link);
	bool		(*remove_remote)(void* user, const char* name);
	bool		(*modbus_object)(void* user, u32 unit, proto_control_object_t kind, u32 a, u32 b, u32 c,
					 const u16* values, u32 count, bool add);	/**< adds the object with those values, or removes it */
	const char*	(*error)(void* user);					/**< why the last callback failed */
};

/** @brief What the control API needs from its server; install with `obs.control.handler = proto_control_handle`. */
struct proto_control_t
{
	net_obs_t*	obs;		/**< remotes and request counters */
	const net_obs_modbus_t* modbus;	/**< the served devices */
	bool		tcp_like;	/**< transport has connections: the disconnect fault is valid */
	bool		mbap;		/**< transport frames have no checksum: corrupt checksum is invalid */
	const proto_control_ops_t*	ops;	/**< changes to the context; NULL: the API only reads and sets values and faults */
};

/** @brief The checks of proto_control_set_endpoint_fault() alone: NULL, else why the fault is refused. */
const char*	proto_control_check_endpoint_fault(fault_kind_t kind, const fault_t* fault, bool tcp_like);

/**
 * @brief Validates and installs an endpoint fault in @p link (shared by the HTTP API, the library and the config).
 *
 * @return NULL on success, else why the fault is refused.
 */
const char*	proto_control_set_endpoint_fault(net_link_t* link, fault_kind_t kind, const fault_t* fault,
					     bool tcp_like);

/** @brief Removes the endpoint fault of @p kind; false when none is set or the kind is no endpoint kind. */
bool	proto_control_clear_endpoint_fault(net_link_t* link, fault_kind_t kind);

/**
 * @brief Reads the endpoint fault of @p kind from @p link.
 * @param link The link of a running endpoint.
 * @param kind Fault kind; only delay, drop, disconnect, corrupt and restart are endpoint kinds.
 * @param out Receives percent or schedule and the delay (or restart down time).
 * @return true when that fault is set; false otherwise.
 */
bool	proto_control_endpoint_fault(const net_link_t* link, fault_kind_t kind, fault_t* out);

/**
 * @brief Serves one `/api/` request.
 *
 * @param user A proto_control_t.
 * @param method HTTP method, e.g. "GET".
 * @param path Path without the query, starting with `/api/`.
 * @param query Text after `?` (without it), or "".
 * @param body NUL-terminated request body, or "".
 * @param out Receives the JSON response body (NUL-terminated).
 * @param cap Size of @p out.
 * @param status Receives the HTTP status code.
 * @return Length of the JSON written to @p out.
 */
u32	proto_control_handle(void* user, const char* method, const char* path, const char* query,
			     const char* body, char* out, u32 cap, int* status);

#endif
