/**
 * @file
 * @brief Modbus TCP (MBAP) server, optionally TLS-wrapped.
 */
#define _GNU_SOURCE
#include "proto/tcp_server.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "net/net_tcp_stream.h"
#include "os/os_time.h"
#include "util/log.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <string.h>

static inline bool
conn_forwarding(const tcp_conn_t* conn)
{
	return conn->forward.fwd.state != REMOTE_FORWARD_IDLE;
}

static inline tcp_conn_t*
tcp_conn(net_stream_conn_t* conn)
{
	return (tcp_conn_t*)conn;
}

static inline void
conn_reset(tcp_conn_t* conn)
{
	conn->rx_len       = 0;
	conn->tx_len       = 0;
	conn->tx_sent      = 0;
	conn->close_req    = false;
	conn->close_reason = NET_CLOSE_NONE;
}

/** @brief Removes the first `size` bytes of the receive buffer. */
static inline void
conn_consume(tcp_conn_t* conn, u32 size)
{
	memmove(conn->rx, conn->rx + size, conn->rx_len - size);
	conn->rx_len -= size;
}

/** @brief Runs the request found at the start of conn->rx and queues the response (if any). */
static void
handle_frame(tcp_server_t* server, tcp_conn_t* conn, u32 frame_size, u64 now_ms)
{
	mbap_header_t		header   = { 0 };
	u8			frame[MBAP_MAX_FRAME];
	fault_decision_t	decision = { 0 };
	u32			len      = net_frame_rx(server->options.obs, conn->stream.base.peer, conn->rx, frame_size,
						       frame, sizeof(frame));

	conn->stream.base.last_activity_ms = now_ms;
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
			  conn->stream.base.peer, len);
		net_obs_rejected(server->options.obs);
		return;
	}
	len = net_mbap_respond(server->options.obs, server->options.devices, server->options.device_count,
			       &server->rng, now_ms, conn->stream.base.peer, &header, frame + MBAP_HEADER_SIZE,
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
conn_process(tcp_server_t* server, tcp_conn_t* conn)
{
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
			LOG_WARN("client %s sent a bad MBAP header, closing", conn->stream.base.peer);
			net_obs_rejected(server->options.obs);
			conn->close_req    = true;
			conn->close_reason = NET_CLOSE_ERROR;
			return;
		}

		frame = mbap_frame_size(&header);
		if (conn->rx_len < frame)
			return;

		handle_frame(server, conn, frame, os_now_ms());
		if (conn->close_req)
			return; /* a fault closes the connection */
		conn_consume(conn, frame);
	}
}

/** @brief Turns the finished forward of a gateway device into the queued response, like handle_frame(). */
static void
conn_forward_done(tcp_server_t* server, tcp_conn_t* conn, u64 now_ms)
{
	fault_decision_t	decision = { 0 };
	u32			len      = net_mbap_forward_finish(server->options.obs, &server->rng, now_ms,
								   conn->stream.base.peer, &conn->forward, conn->tx, &decision);

	conn->stream.base.last_activity_ms = now_ms;
	if (decision.disconnect)
	{
		conn->close_req    = true;
		conn->close_reason = NET_CLOSE_DISCONNECT_FAULT;
		return;
	}
	if (len == 0)
	{
		conn_process(server, conn);	/* nothing to send: a pipelined request may be waiting */
		return;
	}

	conn->tx_len    = len;
	conn->tx_sent   = 0;
	conn->tx_due_ms = now_ms + decision.delay_ms;
}

/* --- net_proto_t adapter --- */

static void
mbap_open(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
	conn_reset(tcp_conn(conn));
}

static void
mbap_close(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	net_forward_cancel(&tcp_conn(conn)->forward);
	conn_reset(tcp_conn(conn));
}

static u32
mbap_rx_room(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	return (u32)sizeof(tcp_conn(conn)->rx) - tcp_conn(conn)->rx_len;
}

static void
mbap_feed(void* actx, net_stream_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	tcp_conn_t* c = tcp_conn(conn);

	(void)now_ms;
	(void)now_us;
	n = MIN(n, (u32)sizeof(c->rx) - c->rx_len);
	memcpy(c->rx + c->rx_len, data, n);
	c->rx_len += n;
	conn_process(actx, c);
}

static void
mbap_eof(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)conn;
	(void)now_ms;
}

static u64
mbap_deadline(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	(void)actx;
	if (tcp_conn(conn)->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	return 0;
}

static void
mbap_tick(void* actx, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	(void)now_us;
	/* The wait hook has stepped the remotes: a forwarded reply that arrived is answered now. */
	if (tcp_conn(conn)->forward.fwd.state == REMOTE_FORWARD_DONE)
		conn_forward_done(actx, tcp_conn(conn), now_ms);
}

static bool
mbap_busy(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	return tcp_conn(conn)->tx_len > 0 || conn_forwarding(tcp_conn(conn));
}

static bool
mbap_reply(void* actx, net_stream_conn_t* conn, net_reply_t* out)
{
	const tcp_conn_t* c = tcp_conn(conn);

	(void)actx;
	if (c->tx_len == 0)
		return false;
	*out = (net_reply_t){ .buf = c->tx, .len = c->tx_len, .sent = c->tx_sent, .due_ms = c->tx_due_ms };
	return true;
}

static void
mbap_reply_sent(void* actx, net_stream_conn_t* conn, u32 n)
{
	tcp_conn_t* c = tcp_conn(conn);

	c->tx_sent += n;
	if (c->tx_sent < c->tx_len)
		return;
	c->tx_len  = 0;
	c->tx_sent = 0;
	conn_process(actx, c);	/* a pipelined request may already be waiting */
}

static bool
mbap_close_requested(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	return tcp_conn(conn)->close_req;
}

static net_close_reason_t
mbap_close_reason(void* actx, net_stream_conn_t* conn)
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

s32
tcp_server_step(tcp_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;
	return net_stream_step(&server->stream, max_wait_ms);
}

void
tcp_server_stop(tcp_server_t* server)
{
	server->stop = 1;
}

elk_result_t
tcp_server_init(tcp_server_t* server, const tcp_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	net_stream_init(&server->stream, &mbap_proto, server, &server->conns[0].stream,
			ARRAY_COUNT(server->conns), sizeof(server->conns[0]), options->idle_timeout_ms,
			options->obs);
	rng_seed(&server->rng, options->seed);

	if (options->tls_enabled)
	{
		if (!net_tls_ctx_init(&server->tls, &options->tls))
		{
			LOG_WARN("cannot configure TLS: %s", server->tls.error);
			return ELK_ERR_LISTEN;
		}
	}

	if (server->tls.ssl_ctx)
		net_stream_set_tls(&server->stream, &server->tls, options->tls_handshake_timeout_ms);
	if (net_stream_listen(&server->stream, options->bind_address, options->port) < 0)
	{
		tcp_server_close(server);
		return ELK_ERR_LISTEN;
	}

	LOG_INFO("listening on %s:%u (%u device%s). Ctrl-C to stop.", options->bind_address,
		 options->port, options->device_count, options->device_count == 1 ? "" : "s");
	if (server->tls.ssl_ctx)
		LOG_INFO("TLS enabled: certificate=%s private-key=%s CA=%s client-certificate=%s",
			 options->tls.certificate, options->tls.private_key,
			 options->tls.ca_certificate ? options->tls.ca_certificate : "(none)",
			 options->tls.require_client_certificate ? "required" : "optional");
	return ELK_OK;
}

void
tcp_server_close(tcp_server_t* server)
{
	bool was_listening = net_stream_listening(&server->stream);

	net_stream_close(&server->stream);
	net_tls_ctx_close(&server->tls);
	if (was_listening)
		LOG_INFO("stopped");
}

elk_result_t
tcp_server_run(tcp_server_t* server, const tcp_server_options_t* options)
{
	elk_result_t	rc = tcp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = tcp_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	tcp_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
