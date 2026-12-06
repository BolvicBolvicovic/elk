/**
 * @file
 * @brief Link faults: delay, drop, disconnect and corrupt bytes of the replies of one server.
 *
 * A link fault belongs to the endpoint (the server's net_obs_t), not to a device, and knows no
 * protocol: the media decide it once per outgoing reply frame, after the adapter built it and
 * after the frame hook, and apply it to the bytes on the wire. Triggers are those of
 * util/trigger.h. The link has its own rng so adding a link fault never changes the rolls of
 * the device faults.
 */
#ifndef NET_LINK_H
#define NET_LINK_H

#include "net/net_proto.h"
#include "util/rng.h"
#include "util/trigger.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum net_link_kind_t net_link_kind_t;
typedef enum net_link_action_t net_link_action_t;
typedef struct net_link_fault_t net_link_fault_t;
typedef struct net_link_t net_link_t;
typedef struct net_link_verdict_t net_link_verdict_t;

/** @brief What a link fault does to a reply frame. */
enum net_link_kind_t
{
	NET_LINK_DELAY,		/**< the reply is held `delay_ms` longer */
	NET_LINK_DROP,		/**< the reply is never written */
	NET_LINK_DISCONNECT,	/**< the reply is dropped and the connection closed (TCP stream media) */
	NET_LINK_CORRUPT,	/**< one byte of the reply is flipped */
	NET_LINK_KINDS,
};

/** @brief One link fault: a percent chance or a schedule, plus the delay of NET_LINK_DELAY. */
struct net_link_fault_t
{
	u32		percent;	/**< 0..100; ignored with a schedule */
	u32		delay_ms;
	u8		schedule_count;	/**< 0..TRIGGER_MAX_STEPS */
	u64		schedule_id;	/**< 0 = no schedule */
	trigger_step_t	schedule[TRIGGER_MAX_STEPS];
};

/** @brief The link faults of one server, at most one per kind, with their trigger progress. */
struct net_link_t
{
	u8			present;			/**< bit per net_link_kind_t */
	net_link_fault_t	by_kind[NET_LINK_KINDS];
	trigger_state_t		state[NET_LINK_KINDS];
	u64			start_ms[NET_LINK_KINDS];	/**< when the fault was set: origin of its schedule */
	u64			fired[NET_LINK_KINDS];		/**< replies a fault of the kind acted on */
	rng_t			rng;
};

/** @brief What to do with one reply frame. */
struct net_link_verdict_t
{
	u32	delay_ms;
	bool	drop;		/**< also set by disconnect */
	bool	disconnect;
	bool	corrupt;
};

/** @brief What a medium does with the reply it is about to write. */
enum net_link_action_t
{
	NET_LINK_SEND,		/**< write it (at its possibly postponed due time) */
	NET_LINK_DROPPED,	/**< tell the adapter it is sent, write nothing */
	NET_LINK_CLOSE,		/**< close the connection (disconnect) */
};

/** @brief Seeds the rng of the link (the fault rolls of a link are a stream of their own). */
void	net_link_seed(net_link_t* link, u32 seed);

/** @brief Sets the fault of @p kind and restarts its schedule at @p now_ms. */
void	net_link_set(net_link_t* link, net_link_kind_t kind, const net_link_fault_t* fault, u64 now_ms);

/** @brief Removes the fault of @p kind; false when none is set. */
bool	net_link_clear(net_link_t* link, net_link_kind_t kind);

/** @brief Name of a kind as in metric labels ("delay", ...). */
const char*	net_link_kind_name(net_link_kind_t kind);

/**
 * @brief Decides one reply frame; counts what acted. With no fault set nothing is rolled.
 *
 * Disconnect wins over drop, drop over delay and corrupt. NULL @p link means no faults.
 */
net_link_verdict_t	net_link_decide(net_link_t* link, u64 now_ms);

/** @brief Flips (XOR 0xFF) one byte of @p buf, chosen by the link rng. */
void	net_link_corrupt(net_link_t* link, u8* buf, u32 len);

/**
 * @brief Decides the reply a stream medium is about to write, once per reply.
 *
 * The first call for a reply decides it and records it in @p conn: a corrupt byte is flipped
 * in place, a delay becomes a later `due_ms`. Later calls only return NET_LINK_SEND. The
 * caller reports the reply done with net_link_conn_reset() once it is complete.
 */
net_link_action_t	net_link_reply(net_link_t* link, net_conn_t* conn, net_reply_t* reply,
				       u64 now_ms);

/** @brief Applies the postponed due time of a decided reply to a view just taken from the adapter. */
static inline void
net_link_view(const net_conn_t* conn, net_reply_t* reply)
{
	if (conn->link_due_ms > reply->due_ms)
		reply->due_ms = conn->link_due_ms;
}

/** @brief Forgets the decision of the reply of @p conn (it completed, or the connection closed). */
static inline void
net_link_conn_reset(net_conn_t* conn)
{
	conn->link_decided = false;
	conn->link_due_ms  = 0;
}

#endif
