/**
 * @file
 * @brief Interface between point actions and machines and the remotes (real PLCs) of a context.
 *
 * The device layer only enqueues: a higher layer (the API) owns the clients, sends the requests
 * without ever blocking and delivers the replies later. A device without ops treats every remote
 * as down.
 */
#ifndef REMOTE_H
#define REMOTE_H

#include "device/device.h"
#include "device/value.h"

typedef struct remote_dest_t remote_dest_t;
typedef struct remote_ops_t remote_ops_t;
/** @brief The remotes of a context (src/api/remote.h), opaque to devices. */
typedef struct remote_hub_t remote_hub_t;

/** @brief Limits of the remotes of one context. */
enum
{
	REMOTE_MAX      = 8,
	REMOTE_NAME_MAX = 32,
};

/** @brief What remote_ops_t::age_ms returns for a remote that never answered. */
#define REMOTE_AGE_NEVER	4294967295.0

/** @brief Where the reply of a remote read goes: a point of a device or a variable of a machine or action. */
struct remote_dest_t
{
	device_t*	dev;
	bool		to_point;
	bool		host;		/**< point: write like a host write (actions) instead of like a machine */
	u8		space;		/**< point: numeric space_kind_t value */
	u32		address;	/**< point */
	val_t*		var;		/**< variable: stable storage of the machine or action */
};

/** @brief Calls a device makes into the context's remotes; every function is called with the context lock held. */
struct remote_ops_t
{
	remote_hub_t*	hub;
	/** @brief Queues a write of one coil or holding register; false when the request was dropped. */
	bool	(*write)(remote_hub_t* hub, u8 remote, u8 unit, space_kind_t space, u32 address, const val_t* value);
	/** @brief Queues a read of one point; its value is delivered to `dest` when the reply arrives. */
	bool	(*read)(remote_hub_t* hub, u8 remote, u8 unit, space_kind_t space, u32 address, const remote_dest_t* dest);
	/** @brief True when the last request of the remote got a reply. */
	bool	(*ok)(remote_hub_t* hub, u8 remote);
	/** @brief Milliseconds since the last reply, REMOTE_AGE_NEVER when there was none. */
	f64	(*age_ms)(remote_hub_t* hub, u8 remote, u64 now_ms);
};

#endif
