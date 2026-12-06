/**
 * @file
 * @brief Protocol adapter interface of the stream media: what a medium asks of a protocol.
 *
 * The medium (see net_tcp_stream.h) owns sockets, accept, the idle sweep, the wait table and
 * the sending of replies; the adapter owns framing, protocol timers, the device and the
 * upstream (gateway) request of each connection. This header names no protocol: it includes
 * nothing from modbus/.
 */
#ifndef NET_PROTO_H
#define NET_PROTO_H

#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct net_proto_t net_proto_t;
typedef struct net_reply_t net_reply_t;
typedef struct net_stream_conn_t net_stream_conn_t;

/** @brief View of the reply an adapter has queued for one connection (the bytes stay in the adapter). */
struct net_reply_t
{
	const u8*	buf;
	u32		len;
	u32		sent;		/**< bytes of buf already written to the peer */
	u64		due_ms;		/**< not written before this time (delay fault) */
};

/**
 * @brief Operations a protocol adapter gives a stream medium.
 *
 * `actx` is the adapter's server context (options, device list, rng), `conn` the connection:
 * the adapter's own connection struct starts with a net_stream_conn_t, so the adapter reaches
 * its per-connection state by a cast and the peer text through the medium's part. All
 * callbacks are mandatory and run inside the server step. The adapter never closes a
 * connection itself: it asks (close_requested) and the medium closes.
 */
struct net_proto_t
{
	const char*	name;

	/** @brief A connection was accepted: reset its adapter state. */
	void	(*open)(void* actx, net_stream_conn_t* conn, u64 now_ms);

	/** @brief The connection is going away: cancel what is upstream and reset the state. */
	void	(*close)(void* actx, net_stream_conn_t* conn);

	/** @brief Most bytes feed() can take now (never 0); the medium reads at most that many. */
	u32	(*rx_room)(void* actx, net_stream_conn_t* conn);

	/** @brief Bytes arrived (n <= rx_room()); the adapter keeps its own receive buffer. */
	void	(*feed)(void* actx, net_stream_conn_t* conn, const u8* data, u32 n, u64 now_ms,
			u64 now_us);

	/** @brief The read side closed (EOF or hangup): process what is left. */
	void	(*eof)(void* actx, net_stream_conn_t* conn, u64 now_ms);

	/**
	 * @brief When the adapter wants tick() next, in the medium's millisecond clock; a value not
	 *        after @p now_ms means now, 0 means no timer.
	 */
	u64	(*deadline)(void* actx, net_stream_conn_t* conn, u64 now_ms);

	/** @brief Timers (frame gap, a finished upstream request); called before and after every wait. */
	void	(*tick)(void* actx, net_stream_conn_t* conn, u64 now_ms, u64 now_us);

	/** @brief A reply is queued or a request is upstream: read nothing new, skip the idle sweep. */
	bool	(*busy)(void* actx, net_stream_conn_t* conn);

	/** @brief Fills @p out with the queued reply; false when none is queued. */
	bool	(*reply)(void* actx, net_stream_conn_t* conn, net_reply_t* out);

	/** @brief The medium wrote @p n more bytes of the reply; the adapter drops it once complete. */
	void	(*reply_sent)(void* actx, net_stream_conn_t* conn, u32 n);

	/** @brief A handled request asked to drop the connection (disconnect fault). */
	bool	(*close_requested)(void* actx, net_stream_conn_t* conn);
};

#endif
