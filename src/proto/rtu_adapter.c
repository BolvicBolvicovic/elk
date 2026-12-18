/**
 * @file
 * @brief The Modbus RTU framing on a byte stream, whatever the link; see rtu_adapter.h.
 */
#define _GNU_SOURCE
#include "proto/rtu_adapter.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "net/net_proto.h"
#include "vlib/macros.h"
#include <string.h>

static inline bool
on_tcp(const rtu_adapter_t* adapter)
{
	return adapter->options.link == PROTO_LINK_TCP;
}

static inline rtu_framer_t*
framer_of(net_conn_t* conn)
{
	return conn->state;
}

/* The framer context of one connection: the shared one, with the peer of this connection. */
static inline rtu_framer_ctx_t
ctx_of(const rtu_adapter_t* adapter, const net_conn_t* conn)
{
	rtu_framer_ctx_t ctx = adapter->ctx;

	ctx.peer = conn->peer;
	return ctx;
}

static void
rtu_open(void* actx, net_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
	rtu_framer_init(framer_of(conn));
}

static void
rtu_close(void* actx, net_conn_t* conn)
{
	rtu_framer_t* f = framer_of(conn);

	(void)actx;
	net_forward_cancel(&f->forward);
	rtu_framer_init(f);
}

static u32
rtu_rx_room(void* actx, net_conn_t* conn)
{
	const rtu_adapter_t*	adapter = actx;
	const rtu_framer_t*	f       = framer_of(conn);
	u32			room    = f->rx_len >= sizeof(f->rx) ?
					  (u32)sizeof(f->rx) - (MODBUS_RTU_MAX_FRAME - 1) :
					  (u32)sizeof(f->rx) - f->rx_len;

	/* A full buffer keeps its newest bytes, see rtu_feed(). Character timing takes one frame at a time. */
	return adapter->ctx.char_timing ? MIN(room, (u32)MODBUS_RTU_MAX_FRAME) : room;
}

static void
rtu_feed(void* actx, net_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	rtu_adapter_t*		adapter = actx;
	rtu_framer_t*		f       = framer_of(conn);
	rtu_framer_ctx_t	ctx     = ctx_of(adapter, conn);

	if (f->rx_len >= sizeof(f->rx))
		rtu_framer_consume(f, f->rx_len - (MODBUS_RTU_MAX_FRAME - 1));
	rtu_framer_note_gap(f, &ctx, now_ms, now_us);
	if (on_tcp(adapter) &&
	    f->fault_disconnect)
		return;
	if (ctx.char_timing)
	{
		rtu_framer_rx_chars(f, &ctx, data, n, now_ms, now_us);
		return;
	}
	n = MIN(n, (u32)sizeof(f->rx) - f->rx_len);
	memcpy(f->rx + f->rx_len, data, n);
	f->rx_len += n;
	f->last_rx_ms = now_ms;
	f->last_rx_us = now_us;
	f->have_rx = true;
	rtu_framer_on_new_data(f, &ctx, now_ms);
}

static void
rtu_eof(void* actx, net_conn_t* conn, u64 now_ms)
{
	rtu_adapter_t*		adapter = actx;
	rtu_framer_t*		f       = framer_of(conn);
	rtu_framer_ctx_t	ctx     = ctx_of(adapter, conn);

	if (on_tcp(adapter))
	{
		if (f->rx_len == 0)
			return;
		rtu_framer_process(f, &ctx, now_ms);
		f->have_rx = f->rx_len > 0;
		return;
	}
	/* Busy: the rest is processed by tick() once the reply is out (or never, after a hang-up). */
	if (rtu_framer_busy(f) ||
	    !f->have_rx ||
	    f->rx_len == 0)
		return;
	rtu_framer_process(f, &ctx, now_ms);
}

static u64
rtu_deadline(void* actx, net_conn_t* conn, u64 now_ms)
{
	const rtu_adapter_t*	adapter = actx;
	const rtu_framer_t*	f       = framer_of(conn);

	if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	if (rtu_framer_busy(f))
		return 0;
	if (f->have_rx &&
	    f->rx_len > 0)
		return f->last_rx_ms + adapter->gap_ms;
	return 0;
}

static void
rtu_tick(void* actx, net_conn_t* conn, u64 now_ms, u64 now_us)
{
	rtu_adapter_t*		adapter = actx;
	rtu_framer_t*		f       = framer_of(conn);
	rtu_framer_ctx_t	ctx     = ctx_of(adapter, conn);

	if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
	{
		/* Queues the reply of the finished forward of a gateway device, like a handled frame. */
		rtu_framer_forward_done(f, &ctx, now_ms, &f->forward);
		if (on_tcp(adapter))
		{
			net_conn_touch(conn, now_ms);
			return;
		}
	}
	if (rtu_framer_gap_due(f, conn->read_closed, now_ms, adapter->gap_ms))
		rtu_framer_on_gap_due(f, &ctx, now_ms, now_us);
}

static bool
rtu_busy(void* actx, net_conn_t* conn)
{
	(void)actx;
	return rtu_framer_busy(framer_of(conn));
}

static bool
rtu_reply(void* actx, net_conn_t* conn, net_reply_t* out)
{
	pending_response_t* p = &framer_of(conn)->pending;

	(void)actx;
	if (!p->active)
		return false;
	*out = (net_reply_t){ .buf = p->buf, .len = p->len, .sent = p->sent, .due_ms = p->due_ms };
	return true;
}

static void
rtu_reply_sent(void* actx, net_conn_t* conn, u32 n)
{
	pending_response_t* p = &framer_of(conn)->pending;

	(void)actx;
	p->sent += n;
	if (p->sent >= p->len)
		pending_response_clear(p);
}

static bool
rtu_close_requested(void* actx, net_conn_t* conn)
{
	/* A serial line has no connection to drop. */
	return on_tcp(actx) &&
	       framer_of(conn)->fault_disconnect;
}

/* The two tables differ only in the name, which the medium prints in its own log lines. */
#define RTU_OPS(label) { \
	.name		 = label, \
	.open		 = rtu_open, \
	.close		 = rtu_close, \
	.rx_room	 = rtu_rx_room, \
	.feed		 = rtu_feed, \
	.eof		 = rtu_eof, \
	.deadline	 = rtu_deadline, \
	.tick		 = rtu_tick, \
	.busy		 = rtu_busy, \
	.reply		 = rtu_reply, \
	.reply_sent	 = rtu_reply_sent, \
	.close_requested = rtu_close_requested, \
}

static const net_proto_t rtu_proto_tcp    = RTU_OPS("rtu");
static const net_proto_t rtu_proto_serial = RTU_OPS("RTU");

const net_proto_t*
rtu_adapter_proto(const rtu_adapter_t* adapter)
{
	return on_tcp(adapter) ? &rtu_proto_tcp : &rtu_proto_serial;
}

void
rtu_adapter_init(rtu_adapter_t* adapter, const proto_server_options_t* options)
{
	bool tcp = options->link == PROTO_LINK_TCP;

	memset(adapter, 0, sizeof(*adapter));
	adapter->options = *options;
	adapter->gap_ms  = rtu_effective_gap_ms(options->frame_gap_ms, options->baud);
	rng_seed(&adapter->rng, options->seed);
	adapter->ctx = (rtu_framer_ctx_t){
		.devices = adapter->options.devices,
		.device_count = adapter->options.device_count,
		.rng = &adapter->rng,
		.frame_gap_ms = options->frame_gap_ms,
		.baud = options->baud,
		.strict_t15 = !tcp && options->strict_t15,
		.char_timing = !tcp && options->char_timing && options->baud > 0,
		.broadcast_execute = options->broadcast_execute,
		.peer = NULL,
		.obs = options->obs,
	};
	for (u32 i = 0; i < ARRAY_COUNT(adapter->conns); i++)
		rtu_framer_init(&adapter->conns[i]);
}
