#define _GNU_SOURCE
#include "proto/ascii_tcp_server.h"
#include "modbus/ascii.h"
#include "modbus/pdu.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "net/net_tcp_stream.h"
#include "util/log.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <string.h>

/**
 * @file
 * @brief Raw Modbus ASCII over TCP byte streams.
 *
 * Framing is CR LF, not silence timing, so a partial frame is expired only after one second
 * without a new byte. Each connection owns its rx buffer and delayed response; devices are
 * borrowed.
 */

static inline void
conn_consume(ascii_tcp_conn_t* conn, u32 n)
{
	if (n >= conn->rx_len)
	{
		conn->rx_len = 0;
		return;
	}
	memmove(conn->rx, conn->rx + n, conn->rx_len - n);
	conn->rx_len -= n;
}

/* Queues the reply of a request, or of a forwarded one, unless a fault or the frame hook drops it. */
static void
conn_queue_reply(ascii_tcp_conn_t* conn, net_obs_t* obs, u64 now_ms, u8 addr, const u8* resp, u32 resp_len,
		 const fault_decision_t* decision)
{
	u32 frame_len;

	if (decision->drop)
		return;

	frame_len = modbus_ascii_encode(conn->pending.buf, addr, resp, resp_len);
	if (frame_len == 0)
		return;
	/* A checksum fault only damages the emitted LRC; the PDU stays intact. */
	if (decision->corrupt == FAULT_CORRUPT_CHECKSUM)
		modbus_ascii_corrupt_lrc(conn->pending.buf, frame_len);
	frame_len = net_frame_trace(obs, NET_FRAME_SENT, conn->stream.base.peer, conn->pending.buf,
				    frame_len, MODBUS_ASCII_MAX_FRAME);
	if (frame_len == 0)
		return;
	conn->pending.active = true;
	conn->pending.len = frame_len;
	conn->pending.sent = 0;
	conn->pending.due_ms = now_ms + decision->delay_ms;
}

/** @brief Queues the reply of the finished forward of a gateway device, like a handled frame. */
static void
conn_forward_done(ascii_tcp_server_t* server, ascii_tcp_conn_t* conn, u64 now_ms)
{
	fault_decision_t	decision = { 0 };
	u8			resp[MODBUS_MAX_PDU];
	u8			addr     = conn->forward.unit;
	u32			resp_len = net_forward_finish(server->options.obs, conn->stream.base.peer, &conn->forward,
							      &server->rng, now_ms, resp, &decision);

	conn->stream.base.last_activity_ms = now_ms;
	if (decision.disconnect)
	{
		conn->fault_disconnect = true;
		return;
	}
	conn_queue_reply(conn, server->options.obs, now_ms, addr, resp, resp_len, &decision);
}

static void
conn_handle_frame(ascii_tcp_server_t* server, ascii_tcp_conn_t* conn, u64 now_ms,
		  const u8* frame, u32 len)
{
	u8			decoded[MODBUS_MAX_PDU + 2];
	u8			addr = 0;
	const u8*		pdu = NULL;
	u32			pdu_len = 0;
	u8			resp[MODBUS_MAX_PDU];
	u32			resp_len = 0;
	device_t*		dev = NULL;
	fault_decision_t	decision = { 0 };
	u8			traced[MODBUS_ASCII_MAX_FRAME];

	len = net_frame_rx(server->options.obs, conn->stream.base.peer, frame, len, traced, sizeof(traced));
	if (len == 0)
		return;
	frame = traced;
	if (!modbus_ascii_decode(frame, len, decoded, &addr, &pdu, &pdu_len))
	{
		net_record_comm_error(server->options.obs, server->options.devices, server->options.device_count);
		return;
	}
	dev = addr ? net_find_device(server->options.devices, server->options.device_count, addr, true) : NULL;
	if (!dev)
	{
		/* broadcast or unknown unit: no response, no request processing; never reaches a device */
		net_obs_request(server->options.obs, conn->stream.base.peer, NULL, addr, pdu[0], NULL, 0, NULL);
		return;
	}

	resp_len = net_handle_pdu(server->options.obs, conn->stream.base.peer, dev, addr, &server->rng, now_ms, pdu, pdu_len,
				  resp, &decision, &conn->forward);
	if (conn->forward.fwd.state != REMOTE_FORWARD_IDLE)
		return;		/* forwarded: conn_forward_done() answers it */
	if (decision.disconnect)
	{
		conn->fault_disconnect = true;
		return;
	}
	conn_queue_reply(conn, server->options.obs, now_ms, addr, resp, resp_len, &decision);
}

static void
conn_process(ascii_tcp_server_t* server, ascii_tcp_conn_t* conn, u64 now_ms)
{
	const u8*	rx = NULL;
	u32		remaining = 0;
	bool		have_frame = false;

	/* Inter-frame whitespace is not a malformed frame. Drop it before the
	 * look-ahead scan and the partial-frame timeout below. */
	while (conn->rx_len > 0)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(conn->rx, conn->rx_len, &len);

		if (scan != MODBUS_ASCII_SCAN_SKIP || len == 0)
			break;
		conn_consume(conn, len);
	}

	rx = conn->rx;
	remaining = conn->rx_len;

	/* Bytes buffered behind a delayed response are not stale just because no
	 * new byte arrived; only a partial frame may be expired. Look past
	 * discardable prefixes so second-colon resync still works there too. */
	while (remaining > 0)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(rx, remaining, &len);

		if (scan == MODBUS_ASCII_SCAN_FRAME)
		{
			have_frame = true;
			break;
		}
		if (scan != MODBUS_ASCII_SCAN_DISCARD || len == 0)
			break;
		rx += len;
		remaining -= len;
	}

	if (!have_frame &&
	    conn->rx_len > 0 &&
	    conn->last_rx_ms > 0)
	{
		u64 idle_ms = now_ms >= conn->last_rx_ms ?
			      now_ms - conn->last_rx_ms : 0;

		if (idle_ms >= ASCII_TCP_INTERCHAR_TIMEOUT_MS)
		{
			conn->rx_len = 0;
			conn->last_rx_ms = 0;
			net_record_comm_error(server->options.obs, server->options.devices, server->options.device_count);
		}
	}

	while (conn->rx_len > 0 &&
	       !conn->fault_disconnect &&
	       !conn->pending.active &&
	       conn->forward.fwd.state == REMOTE_FORWARD_IDLE)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(conn->rx, conn->rx_len, &len);

		if (scan == MODBUS_ASCII_SCAN_SKIP)
		{
			conn_consume(conn, len);
			continue;
		}
		if (scan == MODBUS_ASCII_SCAN_NONE || len == 0)
			break;
		if (scan == MODBUS_ASCII_SCAN_FRAME)
			conn_handle_frame(server, conn, now_ms, conn->rx, len);
		else
			net_record_comm_error(server->options.obs, server->options.devices, server->options.device_count);
		conn_consume(conn, len);
	}
}


static inline ascii_tcp_conn_t*
ascii_conn(net_stream_conn_t* conn)
{
	return (ascii_tcp_conn_t*)conn;
}

static void
ascii_open(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)conn;
	(void)now_ms;
}

static void
ascii_close(void* actx, net_stream_conn_t* conn)
{
	ascii_tcp_conn_t* c = ascii_conn(conn);

	(void)actx;
	net_forward_cancel(&c->forward);
	memset((u8*)c + sizeof(c->stream), 0, sizeof(*c) - sizeof(c->stream));
}

static u32
ascii_rx_room(void* actx, net_stream_conn_t* conn)
{
	ascii_tcp_conn_t* c = ascii_conn(conn);

	(void)actx;
	if (c->rx_len == sizeof(c->rx))
		c->rx_len = 0;	/* cannot resync a full buffer without a colon */
	return (u32)sizeof(c->rx) - c->rx_len;
}

static void
ascii_feed(void* actx, net_stream_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	ascii_tcp_server_t*	server = actx;
	ascii_tcp_conn_t*	c      = ascii_conn(conn);

	(void)now_us;
	conn_process(server, c, now_ms);	/* expire stale bytes before adding new ones */
	if (c->fault_disconnect)
		return;
	n = MIN(n, (u32)sizeof(c->rx) - c->rx_len);
	memcpy(c->rx + c->rx_len, data, n);
	c->rx_len += n;
	c->last_rx_ms = now_ms;
	conn_process(server, c, now_ms);
}

static void
ascii_eof(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	conn_process(actx, ascii_conn(conn), now_ms);
}

static u64
ascii_deadline(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	const ascii_tcp_conn_t* c = ascii_conn(conn);

	(void)actx;
	if (c->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	if (c->forward.fwd.state != REMOTE_FORWARD_IDLE)
		return 0;
	if (c->rx_len > 0 && c->last_rx_ms > 0)
		return c->last_rx_ms + ASCII_TCP_INTERCHAR_TIMEOUT_MS;
	return 0;
}

static void
ascii_tick(void* actx, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	ascii_tcp_server_t*	server = actx;
	ascii_tcp_conn_t*	c      = ascii_conn(conn);

	(void)now_us;
	if (c->forward.fwd.state == REMOTE_FORWARD_DONE)
		conn_forward_done(server, c, now_ms);
	conn_process(server, c, now_ms);
}

static bool
ascii_busy(void* actx, net_stream_conn_t* conn)
{
	const ascii_tcp_conn_t* c = ascii_conn(conn);

	(void)actx;
	return c->pending.active || c->forward.fwd.state != REMOTE_FORWARD_IDLE;
}

static bool
ascii_reply(void* actx, net_stream_conn_t* conn, net_reply_t* out)
{
	const pending_response_t* p = &ascii_conn(conn)->pending;

	(void)actx;
	if (!p->active)
		return false;
	*out = (net_reply_t){ .buf = p->buf, .len = p->len, .sent = p->sent, .due_ms = p->due_ms };
	return true;
}

static void
ascii_reply_sent(void* actx, net_stream_conn_t* conn, u32 n)
{
	pending_response_t* p = &ascii_conn(conn)->pending;

	(void)actx;
	p->sent += n;
	if (p->sent >= p->len)
		pending_response_clear(p);
}

static bool
ascii_close_requested(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	return ascii_conn(conn)->fault_disconnect;
}

static const net_proto_t ascii_tcp_proto = {
	.name		 = "ascii",
	.open		 = ascii_open,
	.close		 = ascii_close,
	.rx_room	 = ascii_rx_room,
	.feed		 = ascii_feed,
	.eof		 = ascii_eof,
	.deadline	 = ascii_deadline,
	.tick		 = ascii_tick,
	.busy		 = ascii_busy,
	.reply		 = ascii_reply,
	.reply_sent	 = ascii_reply_sent,
	.close_requested = ascii_close_requested,
};

s32
ascii_tcp_server_step(ascii_tcp_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;
	return net_stream_step(&server->stream, max_wait_ms);
}

void
ascii_tcp_server_stop(ascii_tcp_server_t* server)
{
	server->stop = 1;
}

elk_result_t
ascii_tcp_server_init(ascii_tcp_server_t* server, const ascii_tcp_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	net_stream_init(&server->stream, &ascii_tcp_proto, server, &server->conns[0].stream,
			ARRAY_COUNT(server->conns), sizeof(server->conns[0]), options->idle_timeout_ms,
			options->obs);
	rng_seed(&server->rng, options->seed);

	if (net_stream_listen(&server->stream, options->bind_address, options->port) < 0)
		return ELK_ERR_LISTEN;
	LOG_INFO("ASCII-over-TCP listening on %s:%u (%u device%s). Ctrl-C to stop.",
		 options->bind_address, options->port, options->device_count,
		 options->device_count == 1 ? "" : "s");
	return ELK_OK;
}

void
ascii_tcp_server_close(ascii_tcp_server_t* server)
{
	bool was_listening = net_stream_listening(&server->stream);

	net_stream_close(&server->stream);
	if (was_listening)
		LOG_INFO("ASCII-over-TCP stopped");
}

elk_result_t
ascii_tcp_server_run(ascii_tcp_server_t* server, const ascii_tcp_server_options_t* options)
{
	elk_result_t	rc = ascii_tcp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = ascii_tcp_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	ascii_tcp_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
