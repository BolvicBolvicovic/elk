/**
 * @file
 * @brief The Modbus ASCII framing on a byte stream, whatever the link; see ascii_adapter.h.
 */
#define _GNU_SOURCE
#include "proto/ascii_adapter.h"
#include "modbus/ascii.h"
#include "modbus/pdu.h"
#include "net/net_obs.h"
#include "vlib/macros.h"
#include <string.h>

static inline ascii_conn_t*
state_of(net_conn_t* conn)
{
	return conn->state;
}

static inline void
consume(ascii_conn_t* c, u32 n)
{
	if (n >= c->rx_len)
	{
		c->rx_len = 0;
		return;
	}
	memmove(c->rx, c->rx + n, c->rx_len - n);
	c->rx_len -= n;
}

/* Queues the reply of a request, or of a forwarded one, unless a fault or the frame hook drops it. */
static void
queue_reply(const ascii_adapter_t* adapter, net_conn_t* conn, u64 now_ms, u8 addr, const u8* resp, u32 resp_len,
	    const fault_decision_t* decision)
{
	ascii_conn_t*	c = state_of(conn);
	u32		frame_len;

	if (decision->drop)
		return;

	frame_len = modbus_ascii_encode(c->pending.buf, addr, resp, resp_len);
	if (frame_len == 0)
		return;
	/* A checksum fault only damages the emitted LRC; the PDU stays intact. */
	if (decision->corrupt == FAULT_CORRUPT_CHECKSUM)
		modbus_ascii_corrupt_lrc(c->pending.buf, frame_len);
	frame_len = net_frame_trace(adapter->options.obs, NET_FRAME_SENT, conn->peer, c->pending.buf,
				    frame_len, MODBUS_ASCII_MAX_FRAME);
	if (frame_len == 0)
		return;
	c->pending.active = true;
	c->pending.len = frame_len;
	c->pending.sent = 0;
	c->pending.due_ms = now_ms + decision->delay_ms;
}

/** @brief True when a disconnect fault can drop this connection: only TCP has one to drop. */
static inline bool
can_disconnect(const ascii_adapter_t* adapter)
{
	return adapter->options.link == PROTO_LINK_TCP;
}

/** @brief Queues the reply of the finished forward of a gateway device, like a handled frame. */
static void
forward_done(ascii_adapter_t* adapter, net_conn_t* conn, u64 now_ms)
{
	ascii_conn_t*		c        = state_of(conn);
	fault_decision_t	decision = { 0 };
	u8			resp[MODBUS_MAX_PDU];
	u8			addr     = c->forward.unit;
	u32			resp_len = net_forward_finish(adapter->options.obs, conn->peer, &c->forward,
							      &adapter->rng, now_ms, resp, &decision);

	net_conn_touch(conn, now_ms);
	if (decision.disconnect &&
	    can_disconnect(adapter))
	{
		c->fault_disconnect = true;
		return;
	}
	queue_reply(adapter, conn, now_ms, addr, resp, resp_len, &decision);
}

static void
handle_frame(ascii_adapter_t* adapter, net_conn_t* conn, u64 now_ms, const u8* frame, u32 len)
{
	ascii_conn_t*		c = state_of(conn);
	u8			decoded[MODBUS_MAX_PDU + 2];
	u8			addr = 0;
	const u8*		pdu = NULL;
	u32			pdu_len = 0;
	u8			resp[MODBUS_MAX_PDU];
	u32			resp_len = 0;
	device_t*		dev = NULL;
	fault_decision_t	decision = { 0 };
	u8			traced[MODBUS_ASCII_MAX_FRAME];

	len = net_frame_rx(adapter->options.obs, conn->peer, frame, len, traced, sizeof(traced));
	if (len == 0)
		return;
	frame = traced;
	if (!modbus_ascii_decode(frame, len, decoded, &addr, &pdu, &pdu_len))
	{
		net_record_comm_error(adapter->options.obs, adapter->options.devices, adapter->options.device_count);
		return;
	}
	dev = addr ? net_find_device(adapter->options.devices, adapter->options.device_count, addr, true) : NULL;
	if (!dev)
	{
		/* broadcast or unknown unit: no response, no request processing; never reaches a device */
		net_obs_request(adapter->options.obs, conn->peer, NULL, addr, pdu[0], NULL, 0, NULL);
		return;
	}

	resp_len = net_handle_pdu(adapter->options.obs, conn->peer, dev, addr, &adapter->rng, now_ms, pdu, pdu_len,
				  resp, &decision, &c->forward);
	if (c->forward.fwd.state != REMOTE_FORWARD_IDLE)
		return;		/* forwarded: forward_done() answers it */
	if (decision.disconnect &&
	    can_disconnect(adapter))
	{
		c->fault_disconnect = true;
		return;
	}
	queue_reply(adapter, conn, now_ms, addr, resp, resp_len, &decision);
}

static void
process(ascii_adapter_t* adapter, net_conn_t* conn, u64 now_ms)
{
	ascii_conn_t*	c = state_of(conn);
	const u8*	rx = NULL;
	u32		remaining = 0;
	bool		have_frame = false;

	/* Inter-frame whitespace is not a malformed frame. Drop it before the
	 * look-ahead scan and the partial-frame timeout below. */
	while (c->rx_len > 0)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(c->rx, c->rx_len, &len);

		if (scan != MODBUS_ASCII_SCAN_SKIP || len == 0)
			break;
		consume(c, len);
	}

	rx = c->rx;
	remaining = c->rx_len;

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
	    c->rx_len > 0 &&
	    c->last_rx_ms > 0)
	{
		u64 idle_ms = now_ms >= c->last_rx_ms ?
			      now_ms - c->last_rx_ms : 0;

		if (idle_ms >= ASCII_INTERCHAR_TIMEOUT_MS)
		{
			/* A stale partial frame would otherwise merge with the next
			 * request; count it like any other discarded frame. */
			c->rx_len = 0;
			c->last_rx_ms = 0;
			net_record_comm_error(adapter->options.obs, adapter->options.devices, adapter->options.device_count);
		}
	}

	while (c->rx_len > 0 &&
	       !c->fault_disconnect &&
	       !c->pending.active &&
	       c->forward.fwd.state == REMOTE_FORWARD_IDLE)
	{
		u32			len = 0;
		modbus_ascii_scan_t	scan = modbus_ascii_scan(c->rx, c->rx_len, &len);

		if (scan == MODBUS_ASCII_SCAN_SKIP)
		{
			consume(c, len);
			continue;
		}
		if (scan == MODBUS_ASCII_SCAN_NONE || len == 0)
			break;
		if (scan == MODBUS_ASCII_SCAN_FRAME)
			handle_frame(adapter, conn, now_ms, c->rx, len);
		else
			net_record_comm_error(adapter->options.obs, adapter->options.devices, adapter->options.device_count);
		consume(c, len);
	}
}

static void
ascii_open(void* actx, net_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
	memset(state_of(conn), 0, sizeof(ascii_conn_t));
}

static void
ascii_close(void* actx, net_conn_t* conn)
{
	ascii_conn_t* c = state_of(conn);

	(void)actx;
	net_forward_cancel(&c->forward);
	memset(c, 0, sizeof(*c));
}

static u32
ascii_rx_room(void* actx, net_conn_t* conn)
{
	ascii_conn_t* c = state_of(conn);

	(void)actx;
	if (c->rx_len == sizeof(c->rx))
		c->rx_len = 0;	/* cannot resync a full buffer without a colon */
	return (u32)sizeof(c->rx) - c->rx_len;
}

static void
ascii_feed(void* actx, net_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	ascii_conn_t* c = state_of(conn);

	(void)now_us;
	process(actx, conn, now_ms);	/* expire stale bytes before adding new ones */
	if (c->fault_disconnect)
		return;
	n = MIN(n, (u32)sizeof(c->rx) - c->rx_len);
	memcpy(c->rx + c->rx_len, data, n);
	c->rx_len += n;
	c->last_rx_ms = now_ms;
	process(actx, conn, now_ms);
}

static void
ascii_eof(void* actx, net_conn_t* conn, u64 now_ms)
{
	process(actx, conn, now_ms);
}

static u64
ascii_deadline(void* actx, net_conn_t* conn, u64 now_ms)
{
	const ascii_conn_t* c = state_of(conn);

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
ascii_tick(void* actx, net_conn_t* conn, u64 now_ms, u64 now_us)
{
	(void)now_us;
	if (state_of(conn)->forward.fwd.state == REMOTE_FORWARD_DONE)
		forward_done(actx, conn, now_ms);
	process(actx, conn, now_ms);
}

static bool
ascii_busy(void* actx, net_conn_t* conn)
{
	const ascii_conn_t* c = state_of(conn);

	(void)actx;
	return c->pending.active || c->forward.fwd.state != REMOTE_FORWARD_IDLE;
}

static bool
ascii_reply(void* actx, net_conn_t* conn, net_reply_t* out)
{
	pending_response_t* p = &state_of(conn)->pending;

	(void)actx;
	if (!p->active)
		return false;
	*out = (net_reply_t){ .buf = p->buf, .len = p->len, .sent = p->sent, .due_ms = p->due_ms };
	return true;
}

static void
ascii_reply_sent(void* actx, net_conn_t* conn, u32 n)
{
	pending_response_t* p = &state_of(conn)->pending;

	(void)actx;
	p->sent += n;
	if (p->sent >= p->len)
		pending_response_clear(p);
}

static bool
ascii_close_requested(void* actx, net_conn_t* conn)
{
	(void)actx;
	return state_of(conn)->fault_disconnect;
}

/* The two tables differ only in the name, which the medium prints in its own log lines. */
#define ASCII_OPS(label) { \
	.name		 = label, \
	.open		 = ascii_open, \
	.close		 = ascii_close, \
	.rx_room	 = ascii_rx_room, \
	.feed		 = ascii_feed, \
	.eof		 = ascii_eof, \
	.deadline	 = ascii_deadline, \
	.tick		 = ascii_tick, \
	.busy		 = ascii_busy, \
	.reply		 = ascii_reply, \
	.reply_sent	 = ascii_reply_sent, \
	.close_requested = ascii_close_requested, \
}

static const net_proto_t ascii_proto_tcp    = ASCII_OPS("ascii");
static const net_proto_t ascii_proto_serial = ASCII_OPS("ASCII");

const net_proto_t*
ascii_adapter_proto(const ascii_adapter_t* adapter)
{
	return can_disconnect(adapter) ? &ascii_proto_tcp : &ascii_proto_serial;
}

void
ascii_adapter_init(ascii_adapter_t* adapter, const proto_server_options_t* options)
{
	memset(adapter, 0, sizeof(*adapter));
	adapter->options = *options;
	rng_seed(&adapter->rng, options->seed);
}
