/**
 * @file
 * @brief The Modbus TCP (MBAP) framing on a byte stream: the adapter of the TCP stream medium; see mbap_adapter.h.
 */
#define _GNU_SOURCE
#include "proto/mbap_adapter.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "net/net_obs.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

static inline bool
conn_forwarding(const mbap_conn_t* conn)
{
	return conn->forward.fwd.state != REMOTE_FORWARD_IDLE;
}

static inline mbap_conn_t*
tcp_conn(net_conn_t* conn)
{
	return conn->state;
}

static inline void
conn_reset(mbap_conn_t* conn)
{
	conn->rx_len       = 0;
	conn->tx_len       = 0;
	conn->tx_sent      = 0;
	conn->close_req    = false;
	conn->close_reason = NET_CLOSE_NONE;
}

/** @brief Removes the first `size` bytes of the receive buffer. */
static inline void
conn_consume(mbap_conn_t* conn, u32 size)
{
	memmove(conn->rx, conn->rx + size, conn->rx_len - size);
	conn->rx_len -= size;
}

/** @brief Runs the request found at the start of conn->rx and queues the response (if any). */
static void
handle_frame(mbap_adapter_t* adapter, net_conn_t* nc, u32 frame_size, u64 now_ms)
{
	mbap_conn_t*		conn     = tcp_conn(nc);
	mbap_header_t		header   = { 0 };
	u8			frame[MBAP_MAX_FRAME];
	fault_decision_t	decision = { 0 };
	u32			len      = net_frame_rx(adapter->options.obs, nc->peer, conn->rx, frame_size,
						       frame, sizeof(frame));

	net_conn_touch(nc, now_ms);
	if (len == 0)
		return;
	/* The hook may have rewritten the frame; the connection is framed by the original header. */
	if (len >= MBAP_HEADER_SIZE)
		mbap_decode(frame, &header);
	if (len < MBAP_HEADER_SIZE + 1 ||
	    !mbap_is_valid(&header) ||
	    mbap_frame_size(&header) != len)
	{
		LOG_DEBUG("client %s frame is malformed after the frame hook (%u bytes), ignored",
			  nc->peer, len);
		net_obs_rejected(adapter->options.obs);
		return;
	}
	len = net_mbap_respond(adapter->options.obs, adapter->options.devices, adapter->options.device_count,
			       &adapter->rng, now_ms, nc->peer, &header, frame + MBAP_HEADER_SIZE,
			       conn->tx, &decision, &conn->forward);

	if (decision.disconnect)
	{
		conn->close_req    = true;
		conn->close_reason = NET_CLOSE_DISCONNECT_FAULT;
		return;
	}
	if (len == 0)
		return;

	conn->tx_len    = len;
	conn->tx_sent   = 0;
	conn->tx_due_ms = now_ms + decision.delay_ms;
}

/** @brief Handles every complete request waiting in the receive buffer, one at a time. */
static void
conn_process(mbap_adapter_t* adapter, net_conn_t* nc)
{
	mbap_conn_t*	conn   = tcp_conn(nc);
	mbap_header_t	header = { 0 };
	u32		frame  = 0;

	while (!conn->close_req &&
	       conn->tx_len == 0 &&
	       !conn_forwarding(conn) &&
	       conn->rx_len >= MBAP_HEADER_SIZE)
	{
		mbap_decode(conn->rx, &header);
		if (!mbap_is_valid(&header))
		{
			LOG_WARN("client %s sent a bad MBAP header, closing", nc->peer);
			net_obs_rejected(adapter->options.obs);
			conn->close_req    = true;
			conn->close_reason = NET_CLOSE_ERROR;
			return;
		}

		frame = mbap_frame_size(&header);
		if (conn->rx_len < frame)
			return;

		handle_frame(adapter, nc, frame, os_now_ms());
		if (conn->close_req)
			return; /* a fault closes the connection */
		conn_consume(conn, frame);
	}
}

/** @brief Turns the finished forward of a gateway device into the queued response, like handle_frame(). */
static void
conn_forward_done(mbap_adapter_t* adapter, net_conn_t* nc, u64 now_ms)
{
	mbap_conn_t*		conn     = tcp_conn(nc);
	fault_decision_t	decision = { 0 };
	u32			len      = net_mbap_forward_finish(adapter->options.obs, &adapter->rng, now_ms,
								   nc->peer, &conn->forward, conn->tx, &decision);

	net_conn_touch(nc, now_ms);
	if (decision.disconnect)
	{
		conn->close_req    = true;
		conn->close_reason = NET_CLOSE_DISCONNECT_FAULT;
		return;
	}
	if (len == 0)
	{
		conn_process(adapter, nc);	/* nothing to send: a pipelined request may be waiting */
		return;
	}

	conn->tx_len    = len;
	conn->tx_sent   = 0;
	conn->tx_due_ms = now_ms + decision.delay_ms;
}

/* --- net_proto_t adapter --- */

static void
mbap_open(void* actx, net_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
	memset(tcp_conn(conn), 0, sizeof(mbap_conn_t));
	conn_reset(tcp_conn(conn));
}

static void
mbap_close(void* actx, net_conn_t* conn)
{
	(void)actx;
	net_forward_cancel(&tcp_conn(conn)->forward);
	conn_reset(tcp_conn(conn));
}

static u32
mbap_rx_room(void* actx, net_conn_t* conn)
{
	(void)actx;
	return (u32)sizeof(tcp_conn(conn)->rx) - tcp_conn(conn)->rx_len;
}

static void
mbap_feed(void* actx, net_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	mbap_conn_t* c = tcp_conn(conn);

	(void)now_ms;
	(void)now_us;
	n = MIN(n, (u32)sizeof(c->rx) - c->rx_len);
	memcpy(c->rx + c->rx_len, data, n);
	c->rx_len += n;
	conn_process(actx, conn);
}

static void
mbap_eof(void* actx, net_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)conn;
	(void)now_ms;
}

static u64
mbap_deadline(void* actx, net_conn_t* conn, u64 now_ms)
{
	(void)actx;
	if (tcp_conn(conn)->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	return 0;
}

static void
mbap_tick(void* actx, net_conn_t* conn, u64 now_ms, u64 now_us)
{
	(void)now_us;
	/* The wait hook has stepped the remotes: a forwarded reply that arrived is answered now. */
	if (tcp_conn(conn)->forward.fwd.state == REMOTE_FORWARD_DONE)
		conn_forward_done(actx, conn, now_ms);
}

static bool
mbap_busy(void* actx, net_conn_t* conn)
{
	(void)actx;
	return tcp_conn(conn)->tx_len > 0 || conn_forwarding(tcp_conn(conn));
}

static bool
mbap_reply(void* actx, net_conn_t* conn, net_reply_t* out)
{
	mbap_conn_t* c = tcp_conn(conn);

	(void)actx;
	if (c->tx_len == 0)
		return false;
	*out = (net_reply_t){ .buf = c->tx, .len = c->tx_len, .sent = c->tx_sent, .due_ms = c->tx_due_ms };
	return true;
}

static void
mbap_reply_sent(void* actx, net_conn_t* conn, u32 n)
{
	mbap_conn_t* c = tcp_conn(conn);

	c->tx_sent += n;
	if (c->tx_sent < c->tx_len)
		return;
	c->tx_len  = 0;
	c->tx_sent = 0;
	conn_process(actx, conn);	/* a pipelined request may already be waiting */
}

static bool
mbap_close_requested(void* actx, net_conn_t* conn)
{
	(void)actx;
	return tcp_conn(conn)->close_req;
}

static net_close_reason_t
mbap_close_reason(void* actx, net_conn_t* conn)
{
	(void)actx;
	return tcp_conn(conn)->close_reason;
}

static const net_proto_t mbap_proto = {
	.name		 = "mbap",
	.open		 = mbap_open,
	.close		 = mbap_close,
	.rx_room	 = mbap_rx_room,
	.feed		 = mbap_feed,
	.eof		 = mbap_eof,
	.deadline	 = mbap_deadline,
	.tick		 = mbap_tick,
	.busy		 = mbap_busy,
	.reply		 = mbap_reply,
	.reply_sent	 = mbap_reply_sent,
	.close_requested = mbap_close_requested,
	.close_reason	 = mbap_close_reason,
};

const net_proto_t*
mbap_adapter_proto(void)
{
	return &mbap_proto;
}

void
mbap_adapter_init(mbap_adapter_t* adapter, const proto_server_options_t* options)
{
	memset(adapter, 0, sizeof(*adapter));
	adapter->options = *options;
	rng_seed(&adapter->rng, options->seed);
}
