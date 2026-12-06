#define _GNU_SOURCE
#include "proto/ascii_server.h"
#include "modbus/ascii.h"
#include "modbus/pdu.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "net/net_serial_stream.h"
#include "util/log.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <string.h>

/**
 * @file
 * @brief Modbus ASCII server on a serial-like byte stream.
 *
 * ASCII frames are delimited by CR LF, so unlike RTU there is no inter-frame silence timing.
 * Complete frames are dispatched as soon as the terminator arrives, including several frames
 * delivered in one read(). A partial frame with no further bytes for one second is dropped so
 * it cannot corrupt a later request.
 */

/** @brief Time without a byte after which a partial frame is dropped. */
enum
{
	ASCII_INTERCHAR_TIMEOUT_MS = 1000,
};

static inline void
ascii_consume(ascii_server_t* server, u32 n)
{
	if (n >= server->conn.rx_len)
	{
		server->conn.rx_len = 0;
		return;
	}
	memmove(server->conn.rx, server->conn.rx + n, server->conn.rx_len - n);
	server->conn.rx_len -= n;
}

/* Queues the reply of a request, or of a forwarded one, unless a fault or the frame hook drops it. */
static void
ascii_queue_reply(ascii_server_t* server, u64 now_ms, u8 addr, const u8* resp, u32 resp_len,
		  const fault_decision_t* decision)
{
	u32 frame_len;

	if (decision->drop)
		return;

	frame_len = modbus_ascii_encode(server->conn.pending.buf, addr, resp, resp_len);
	if (frame_len == 0)
		return;
	/* A checksum fault only damages the emitted LRC; the PDU stays intact. */
	if (decision->corrupt == FAULT_CORRUPT_CHECKSUM)
		modbus_ascii_corrupt_lrc(server->conn.pending.buf, frame_len);
	frame_len = net_frame_trace(server->options.obs, NET_FRAME_SENT, NULL, server->conn.pending.buf, frame_len,
				    MODBUS_ASCII_MAX_FRAME);
	if (frame_len == 0)
		return;
	server->conn.pending.active = true;
	server->conn.pending.len = frame_len;
	server->conn.pending.sent = 0;
	server->conn.pending.due_ms = now_ms + decision->delay_ms;
}

/** @brief Queues the reply of the finished forward of a gateway device. */
static void
ascii_forward_done(ascii_server_t* server, u64 now_ms)
{
	fault_decision_t	decision = { 0 };
	u8			resp[MODBUS_MAX_PDU];
	u8			addr     = server->conn.forward.unit;
	u32			resp_len = net_forward_finish(server->options.obs, NULL, &server->conn.forward, &server->rng,
							      now_ms, resp, &decision);

	ascii_queue_reply(server, now_ms, addr, resp, resp_len, &decision);
}

static void
ascii_handle_frame(ascii_server_t* server, u64 now_ms, const u8* frame, u32 len)
{
	u8			decoded[MODBUS_MAX_PDU + 2];
	u8			addr = 0;
	const u8*		pdu = NULL;
	u32			pdu_len = 0;
	u8			resp[MODBUS_MAX_PDU];
	u32			resp_len = 0;
	net_forward_t*		slot;
	device_t*		dev = NULL;
	fault_decision_t	decision = { 0 };
	u8			traced[MODBUS_ASCII_MAX_FRAME];

	len = net_frame_rx(server->options.obs, NULL, frame, len, traced, sizeof(traced));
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
		/* broadcast or unknown unit: no response; never reaches a device */
		net_obs_request(server->options.obs, NULL, NULL, addr, pdu[0], NULL, 0, NULL);
		return;
	}

	slot = &server->conn.forward;
	resp_len = net_handle_pdu(server->options.obs, NULL, dev, addr, &server->rng, now_ms, pdu, pdu_len,
				  resp, &decision, slot);
	if (slot->fwd.state != REMOTE_FORWARD_IDLE)
		return;		/* forwarded: ascii_forward_done() queues the reply */
	ascii_queue_reply(server, now_ms, addr, resp, resp_len, &decision);
}

static void
ascii_process(ascii_server_t* server, u64 now_ms)
{
	const u8*	rx = NULL;
	u32		remaining = 0;
	bool		have_frame = false;

	/* Inter-frame whitespace is not a malformed frame. Drop it before the
	 * look-ahead scan and the partial-frame timeout below. */
	while (server->conn.rx_len > 0)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(server->conn.rx, server->conn.rx_len, &len);

		if (scan != MODBUS_ASCII_SCAN_SKIP || len == 0)
			break;
		ascii_consume(server, len);
	}

	rx = server->conn.rx;
	remaining = server->conn.rx_len;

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
	    server->conn.rx_len > 0 &&
	    server->conn.last_rx_ms > 0)
	{
		u64 idle_ms = now_ms >= server->conn.last_rx_ms ?
			      now_ms - server->conn.last_rx_ms : 0;

		if (idle_ms >= ASCII_INTERCHAR_TIMEOUT_MS)
		{
			/* A stale partial frame would otherwise merge with the next
			 * request; count it like any other discarded frame. */
			server->conn.rx_len = 0;
			server->conn.last_rx_ms = 0;
			net_record_comm_error(server->options.obs, server->options.devices, server->options.device_count);
		}
	}

	while (server->conn.rx_len > 0 &&
	       !server->conn.pending.active &&
	       server->conn.forward.fwd.state == REMOTE_FORWARD_IDLE)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(server->conn.rx, server->conn.rx_len, &len);

		if (scan == MODBUS_ASCII_SCAN_SKIP)
		{
			ascii_consume(server, len);
			continue;
		}
		if (scan == MODBUS_ASCII_SCAN_NONE || len == 0)
			break;
		if (scan == MODBUS_ASCII_SCAN_FRAME)
			ascii_handle_frame(server, now_ms, server->conn.rx, len);
		else
			net_record_comm_error(server->options.obs, server->options.devices, server->options.device_count);
		ascii_consume(server, len);
	}
}

static inline ascii_server_t*
ascii_ctx(void* actx)
{
	return actx;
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
	ascii_conn_t* c = (ascii_conn_t*)conn;

	(void)actx;
	net_forward_cancel(&c->forward);
	memset((u8*)c + sizeof(c->stream), 0, sizeof(*c) - sizeof(c->stream));
}

static u32
ascii_rx_room(void* actx, net_stream_conn_t* conn)
{
	ascii_conn_t* c = (ascii_conn_t*)conn;

	(void)actx;
	if (c->rx_len == sizeof(c->rx))
		c->rx_len = 0;	/* cannot resync a full buffer without a colon */
	return (u32)sizeof(c->rx) - c->rx_len;
}

static void
ascii_feed(void* actx, net_stream_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	ascii_server_t*	server = ascii_ctx(actx);
	ascii_conn_t*	c      = (ascii_conn_t*)conn;

	(void)now_us;
	ascii_process(server, now_ms);	/* expire stale bytes before adding new ones */
	n = MIN(n, (u32)sizeof(c->rx) - c->rx_len);
	memcpy(c->rx + c->rx_len, data, n);
	c->rx_len += n;
	c->last_rx_ms = now_ms;
	ascii_process(server, now_ms);
}

static void
ascii_eof(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	(void)conn;
	ascii_process(ascii_ctx(actx), now_ms);
}

static u64
ascii_deadline(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	const ascii_conn_t* c = (const ascii_conn_t*)conn;

	(void)actx;
	if (c->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	if (c->forward.fwd.state != REMOTE_FORWARD_IDLE)
		return 0;
	if (c->rx_len > 0 &&
	    c->last_rx_ms > 0)
		return c->last_rx_ms + ASCII_INTERCHAR_TIMEOUT_MS;
	return 0;
}

static void
ascii_tick(void* actx, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	ascii_server_t*	server = ascii_ctx(actx);

	(void)now_us;
	if (((ascii_conn_t*)conn)->forward.fwd.state == REMOTE_FORWARD_DONE)
		ascii_forward_done(server, now_ms);
	ascii_process(server, now_ms);
}

static bool
ascii_busy(void* actx, net_stream_conn_t* conn)
{
	const ascii_conn_t* c = (const ascii_conn_t*)conn;

	(void)actx;
	return c->pending.active || c->forward.fwd.state != REMOTE_FORWARD_IDLE;
}

static bool
ascii_reply(void* actx, net_stream_conn_t* conn, net_reply_t* out)
{
	const pending_response_t* p = &((ascii_conn_t*)conn)->pending;

	(void)actx;
	if (!p->active)
		return false;
	*out = (net_reply_t){ .buf = p->buf, .len = p->len, .sent = p->sent, .due_ms = p->due_ms };
	return true;
}

static void
ascii_reply_sent(void* actx, net_stream_conn_t* conn, u32 n)
{
	pending_response_t* p = &((ascii_conn_t*)conn)->pending;

	(void)actx;
	p->sent += n;
	if (p->sent >= p->len)
		pending_response_clear(p);
}

static bool
ascii_close_requested(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	(void)conn;
	return false;	/* a serial line has no connection to drop */
}

static const net_proto_t ascii_proto = {
	.name		 = "ASCII",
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

static inline void
ascii_log_startup(const ascii_server_options_t* options)
{
	LOG_INFO("ASCII listening on fd %d (%u device%s). Ctrl-C to stop.",
		 options->fd, options->device_count, options->device_count == 1 ? "" : "s");
}

s32
ascii_server_step(ascii_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;
	return net_serial_step(&server->line, max_wait_ms);
}

void
ascii_server_stop(ascii_server_t* server)
{
	server->stop = 1;
}

elk_result_t
ascii_server_init(ascii_server_t* server, const ascii_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	rng_seed(&server->rng, options->seed);
	net_serial_init(&server->line, &ascii_proto, server, &server->conn.stream, options->fd,
			&options->rs485, options->baud, options->char_bits, 0, options->obs);
	ascii_log_startup(options);
	server->open = true;
	return ELK_OK;
}

void
ascii_server_close(ascii_server_t* server)
{
	if (!server->open)
		return;
	server->open = false;
	net_serial_close(&server->line);
	LOG_INFO("ASCII stopped");
}

elk_result_t
ascii_server_run(ascii_server_t* server, const ascii_server_options_t* options)
{
	elk_result_t	rc = ascii_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = ascii_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	ascii_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
