/**
 * @file
 * @brief Protocol adapter interfaces of the media: what a medium asks of a protocol.
 *
 * The stream medium (see net_tcp_stream.h) owns sockets, accept, the idle sweep, the wait table
 * and the sending of replies; the datagram medium (see net_udp_dgram.h) owns the socket, the
 * read burst and the delayed sending. The adapter owns framing, protocol timers, the device and
 * the upstream (gateway) request. The outbound stream medium (see net_tcp_out.h) connects to a
 * server instead of listening, and keeps the connection up. This header names no protocol: it
 * includes nothing from modbus/.
 */
#ifndef NET_PROTO_H
#define NET_PROTO_H

#include "net/net_close.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct net_proto_t net_proto_t;
typedef struct net_reply_t net_reply_t;
typedef struct net_conn_t net_conn_t;
typedef struct net_dgram_proto_t net_dgram_proto_t;
typedef struct net_dgram_reply_t net_dgram_reply_t;
typedef struct net_udp_peer_t net_udp_peer_t;
typedef struct net_out_proto_t net_out_proto_t;

/**
 * @brief What every medium shares with its adapter: the medium owns one per connection, and the
 *        adapter reaches everything else through it.
 *
 * `state` is the adapter's own state for this connection (the medium is handed the storage at
 * init and points each connection at its slot), so an adapter never sees the medium's connection
 * type: it asks the medium for the peer text and tells it about activity through this struct.
 */
struct net_conn_t
{
	bool		read_closed;	/**< the peer closed its side; a queued reply is still sent */
	bool		link_decided;	/**< the link faults have been rolled for the queued reply (net_link.h) */
	u64		link_due_ms;	/**< a link delay postpones the queued reply until then; 0 = none */
	void*		state;		/**< the adapter's state of this connection, set by the medium */
	const char*	peer;		/**< who is on the other end, for logs; NULL on a serial line */
	u64*		activity_ms;	/**< the medium's idle stamp of this connection; NULL = no idle timer */
};

/** @brief Tells the medium the connection did something at @p now_ms, so the idle sweep spares it. */
static inline void
net_conn_touch(net_conn_t* conn, u64 now_ms)
{
	if (conn->activity_ms)
		*conn->activity_ms = now_ms;
}

/** @brief View of the reply an adapter has queued for one connection (the bytes stay in the adapter). */
struct net_reply_t
{
	u8*		buf;		/**< owned by the adapter; the medium may flip a byte (corrupt link fault) */
	u32		len;
	u32		sent;		/**< bytes of buf already written to the peer */
	u64		due_ms;		/**< not written before this time (delay fault) */
};

/**
 * @brief Operations a protocol adapter gives a stream medium.
 *
 * `actx` is the adapter's server context (options, device list, rng), `conn` the connection:
 * `conn` is the medium's connection (see net_conn_t), whose `state` is the adapter's state for it. All
 * callbacks but close_reason are mandatory and run inside the server step. The adapter never closes a
 * connection itself: it asks (close_requested) and the medium closes.
 */
struct net_proto_t
{
	const char*	name;

	/**
	 * @brief Optional, false by default: the medium also reads from a connection while a reply is
	 *        queued (unless busy() is true), so a protocol with unsolicited output, whose queue may
	 *        never be empty, still gets the client's keep-alives and requests. Without it a queued
	 *        reply blocks reading until it is sent, which is what a request/response protocol wants.
	 */
	bool	duplex;

	/** @brief A connection was accepted: reset its adapter state. */
	void	(*open)(void* actx, net_conn_t* conn, u64 now_ms);

	/** @brief The connection is going away: cancel what is upstream and reset the state. */
	void	(*close)(void* actx, net_conn_t* conn);

	/**
	 * @brief Most bytes feed() can take now; the medium reads at most that many. 0 means the
	 *        receive buffer is full and cannot drain: the medium closes the connection.
	 */
	u32	(*rx_room)(void* actx, net_conn_t* conn);

	/** @brief Bytes arrived (n <= rx_room()); the adapter keeps its own receive buffer. */
	void	(*feed)(void* actx, net_conn_t* conn, const u8* data, u32 n, u64 now_ms,
			u64 now_us);

	/** @brief The read side closed (EOF or hangup): process what is left. */
	void	(*eof)(void* actx, net_conn_t* conn, u64 now_ms);

	/**
	 * @brief When the adapter wants tick() next, in the medium's millisecond clock; a value not
	 *        after @p now_ms means now, 0 means no timer.
	 */
	u64	(*deadline)(void* actx, net_conn_t* conn, u64 now_ms);

	/** @brief Timers (frame gap, a finished upstream request); called before and after every wait. */
	void	(*tick)(void* actx, net_conn_t* conn, u64 now_ms, u64 now_us);

	/** @brief A reply is queued or a request is upstream: read nothing new, skip the idle sweep. */
	bool	(*busy)(void* actx, net_conn_t* conn);

	/** @brief Fills @p out with the queued reply; false when none is queued. */
	bool	(*reply)(void* actx, net_conn_t* conn, net_reply_t* out);

	/** @brief The medium wrote @p n more bytes of the reply; the adapter drops it once complete. */
	void	(*reply_sent)(void* actx, net_conn_t* conn, u32 n);

	/** @brief A handled request asked to drop the connection (disconnect fault). */
	bool	(*close_requested)(void* actx, net_conn_t* conn);

	/** @brief Optional: why a requested close happens (a bad frame header, ...); NULL = disconnect fault. */
	net_close_reason_t	(*close_reason)(void* actx, net_conn_t* conn);
};

/** @brief View of the reply an adapter produced for one datagram (the bytes stay in the adapter). */
struct net_dgram_reply_t
{
	const u8*	buf;
	u32		len;		/**< at most NET_UDP_MAX_DATAGRAM */
	u64		due_ms;		/**< not sent before this time (delay fault) */
};

/**
 * @brief Operations a protocol adapter gives a datagram medium.
 *
 * `actx` is the adapter's server context. Every datagram is independent: the adapter keeps
 * whatever it needs per peer (gateway forwards) itself. The reply buffer is read by the medium
 * right after the call (sent or copied into its delayed-send table), so the adapter may reuse
 * it on the next call. Callbacks run inside the server step; none may be NULL.
 */
struct net_dgram_proto_t
{
	const char*	name;
	u32		max_datagram;	/**< larger datagrams are dropped (<= NET_UDP_MAX_DATAGRAM) */

	/** @brief One datagram arrived; false when it needs no reply, else fills @p out. */
	bool	(*datagram)(void* actx, const net_udp_peer_t* peer, u8* data, u32 len, u64 now_ms,
			    net_dgram_reply_t* out);

	/**
	 * @brief When the adapter wants tick() next, in the medium's millisecond clock; a value not
	 *        after @p now_ms means now, 0 means no timer.
	 */
	u64	(*deadline)(void* actx, u64 now_ms);

	/**
	 * @brief Timers (a finished gateway forward): fills @p peer and @p out with one reply;
	 *        false when no more are due. The medium calls it until false, before and after
	 *        every wait.
	 */
	bool	(*tick)(void* actx, u64 now_ms, const net_udp_peer_t** peer, net_dgram_reply_t* out);

	/** @brief The endpoint restarts (restart fault): abandon what is upstream and forget what is pending. */
	void	(*reset)(void* actx);
};

/**
 * @brief Operations a protocol adapter gives the outbound stream medium (one connection the
 *        medium opens to a server and keeps up).
 *
 * `actx` is the adapter's own context. The adapter sends through net_tcp_out_send(), which only
 * queues the frame; the medium writes it later. connected(), feed() and tick() may send;
 * deadline() and tick() are called only while the connection is up. Callbacks run inside the
 * medium's step and none may be NULL. The adapter never closes the connection itself: it asks
 * (close_requested) and the medium closes and reconnects with backoff.
 */
struct net_out_proto_t
{
	const char*	name;

	/** @brief The connection is up: reset the adapter state and queue its opening frame (a handshake). */
	void	(*connected)(void* actx, u64 now_ms);

	/** @brief Bytes arrived; the adapter keeps its own reassembly buffer. */
	void	(*feed)(void* actx, const u8* data, u32 n, u64 now_ms);

	/** @brief The connection that was up is gone (frames still queued are lost): reset the state. */
	void	(*disconnected)(void* actx, net_close_reason_t reason, u64 now_ms);

	/**
	 * @brief When the adapter wants tick() next, in the medium's millisecond clock; a value not
	 *        after @p now_ms means now, 0 means no timer.
	 */
	u64	(*deadline)(void* actx, u64 now_ms);

	/** @brief Timers and frames to publish; called before and after every wait. */
	void	(*tick)(void* actx, u64 now_ms);

	/** @brief The adapter met a protocol violation (a bad reply): drop the connection. */
	bool	(*close_requested)(void* actx);
};

#endif
