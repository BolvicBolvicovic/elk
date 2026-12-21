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
#include "device/encode.h"
#include "device/value.h"

typedef struct remote_dest_t remote_dest_t;
typedef struct remote_target_t remote_target_t;
typedef struct remote_forward_t remote_forward_t;
typedef enum remote_forward_state_t remote_forward_state_t;
typedef struct remote_ops_t remote_ops_t;
/** @brief The remotes of a context (src/api/remote.h), opaque to devices. */
typedef struct remote_hub_t remote_hub_t;

/** @brief Limits of the remotes of one context. */
enum
{
	REMOTE_MAX      = 8,
	REMOTE_NAME_MAX = 32,
	REMOTE_PDU_MAX  = 253,	/**< largest Modbus PDU (MODBUS_MAX_PDU; device/ cannot include modbus/, api/remote.c checks it) */
};

/** @brief Progress of a remote_forward_t. */
enum remote_forward_state_t
{
	REMOTE_FORWARD_IDLE,	/**< unused */
	REMOTE_FORWARD_WAITING,	/**< queued or in flight at the remote */
	REMOTE_FORWARD_DONE,	/**< `resp` holds the reply PDU: the remote's or a synthesized exception */
};

/**
 * @brief One request PDU forwarded as is to a remote (a gateway device), and its reply.
 *
 * Owned by the transport slot that waits for it; it must stay at a stable address while WAITING.
 * The reply is the remote's PDU (normal or exception), or an exception PDU the hub made up: 0x0B
 * when the remote did not answer in time, 0x0A for any other failure.
 */
struct remote_forward_t
{
	remote_forward_state_t	state;
	u8			unit;		/**< unit id sent to the remote; 0 = the remote's default */
	u32			req_len;
	u8			req[REMOTE_PDU_MAX];
	u32			resp_len;
	u8			resp[REMOTE_PDU_MAX];
};

/**
 * @brief The point of a remote a request is about: where it is and how its registers are laid out.
 *
 * For a Modbus remote a point is a table and an address; for an MQTT remote it is `topic`, with the space
 * SPACE_COIL for a boolean and SPACE_HOLDING for a number. A bit table
 * (`SPACE_COIL`, `SPACE_DISCRETE`) has type VT_BOOL; a register table has a numeric type that
 * takes 1, 2 or 4 registers (never VT_STRING).
 */
struct remote_target_t
{
	u8		unit;		/**< unit id sent; 0 = the remote's default */
	u8		space;		/**< numeric space_kind_t value */
	u32		address;
	value_type_t	type;
	word_order_t	order;		/**< 32- and 64-bit types */
	byte_order_t	byte_order;
	const char*	topic;		/**< an MQTT remote: the topic (copied by the call); NULL for a Modbus point */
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
	/** @brief Queues a write of one coil or holding point; false when the request was dropped. */
	bool	(*write)(remote_hub_t* hub, u8 remote, const remote_target_t* target, const val_t* value);
	/** @brief Queues a read of one point; its value is delivered to `dest` when the reply arrives. */
	bool	(*read)(remote_hub_t* hub, u8 remote, const remote_target_t* target, const remote_dest_t* dest);
	/** @brief True when the last request of the remote got a reply. */
	bool	(*ok)(remote_hub_t* hub, u8 remote);
	/** @brief Milliseconds since the last reply, REMOTE_AGE_NEVER when there was none. */
	f64	(*age_ms)(remote_hub_t* hub, u8 remote, u64 now_ms);
	/**
	 * @brief Queues `fwd` (already WAITING, request filled in) for `remote`; false when the queue
	 *        is full or the remote unknown.
	 */
	bool	(*forward)(remote_hub_t* hub, u8 remote, remote_forward_t* fwd);
	/**
	 * @brief Forgets `fwd` whatever its state: removed from the queue, or detached from the request
	 *        in flight (which still runs to its end so the stream stays in step). The slot is never
	 *        touched afterwards.
	 */
	void	(*cancel)(remote_hub_t* hub, remote_forward_t* fwd);
};

#endif
