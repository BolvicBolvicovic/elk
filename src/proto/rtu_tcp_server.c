/**
 * @file
 * @brief Modbus RTU frames over TCP connections.
 */
#define _GNU_SOURCE
#include "proto/rtu_tcp_server.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "net/net_tcp_stream.h"
#include "proto/rtu_framer.h"
#include "util/log.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <string.h>

static void
rtu_tcp_init_ctx(rtu_tcp_server_t* server)
{
	server->ctx = (rtu_framer_ctx_t){
		.devices = server->options.devices,
		.device_count = server->options.device_count,
		.rng = &server->rng,
		.frame_gap_ms = server->options.frame_gap_ms,
		.baud = server->options.baud,
		.strict_t15 = false,
		.broadcast_execute = server->options.broadcast_execute,
		.peer = NULL,
		.obs = server->options.obs,
	};
}

static inline rtu_tcp_conn_t*
rtu_conn(net_stream_conn_t* conn)
{
	return (rtu_tcp_conn_t*)conn;
}

static inline rtu_framer_ctx_t
rtu_ctx(rtu_tcp_server_t* server, net_stream_conn_t* conn)
{
	rtu_framer_ctx_t ctx = server->ctx;

	ctx.peer = conn->base.peer;
	return ctx;
}

static void
rtu_open(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
	rtu_framer_init(&rtu_conn(conn)->framer);
}

static void
rtu_close(void* actx, net_stream_conn_t* conn)
{
	rtu_tcp_conn_t* c = rtu_conn(conn);

	(void)actx;
	net_forward_cancel(&c->framer.forward);
	rtu_framer_init(&c->framer);
}

static u32
rtu_rx_room(void* actx, net_stream_conn_t* conn)
{
	const rtu_framer_t* f = &rtu_conn(conn)->framer;

	(void)actx;
	/* A full buffer keeps its newest bytes, see rtu_feed(). */
	if (f->rx_len >= sizeof(f->rx))
		return (u32)sizeof(f->rx) - (MODBUS_RTU_MAX_FRAME - 1);
	return (u32)sizeof(f->rx) - f->rx_len;
}

static void
rtu_feed(void* actx, net_stream_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	rtu_tcp_server_t*	server = actx;
	rtu_framer_t*		f      = &rtu_conn(conn)->framer;
	rtu_framer_ctx_t	ctx    = rtu_ctx(server, conn);

	if (f->rx_len >= sizeof(f->rx))
		rtu_framer_consume(f, f->rx_len - (MODBUS_RTU_MAX_FRAME - 1));
	rtu_framer_note_gap(f, &ctx, now_ms, now_us);
	if (f->fault_disconnect)
		return;
	n = MIN(n, (u32)sizeof(f->rx) - f->rx_len);
	memcpy(f->rx + f->rx_len, data, n);
	f->rx_len += n;
	f->last_rx_ms = now_ms;
	f->last_rx_us = now_us;
	f->have_rx = true;
	rtu_framer_on_new_data(f, &ctx, now_ms);
}

static void
rtu_eof(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	rtu_tcp_server_t*	server = actx;
	rtu_framer_t*		f      = &rtu_conn(conn)->framer;
	rtu_framer_ctx_t	ctx    = rtu_ctx(server, conn);

	if (f->rx_len == 0)
		return;
	rtu_framer_process(f, &ctx, now_ms);
	f->have_rx = f->rx_len > 0;
}

static u64
rtu_deadline(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	rtu_tcp_server_t*	server = actx;
	const rtu_framer_t*	f      = &rtu_conn(conn)->framer;

	if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	if (rtu_framer_busy(f))
		return 0;
	if (f->have_rx && f->rx_len > 0)
		return f->last_rx_ms + server->gap_ms;
	return 0;
}

static void
rtu_tick(void* actx, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	rtu_tcp_server_t*	server = actx;
	rtu_framer_t*		f      = &rtu_conn(conn)->framer;
	rtu_framer_ctx_t	ctx    = rtu_ctx(server, conn);

	if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
	{
		/* Queues the reply of the finished forward of a gateway device, like a handled frame. */
		rtu_framer_forward_done(f, &ctx, now_ms, &f->forward);
		conn->base.last_activity_ms = now_ms;
		return;
	}
	if (rtu_framer_gap_due(f, conn->read_closed, now_ms, server->gap_ms))
		rtu_framer_on_gap_due(f, &ctx, now_ms, now_us);
}

static bool
rtu_busy(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	return rtu_framer_busy(&rtu_conn(conn)->framer);
}

static bool
rtu_reply(void* actx, net_stream_conn_t* conn, net_reply_t* out)
{
	const pending_response_t* p = &rtu_conn(conn)->framer.pending;

	(void)actx;
	if (!p->active)
		return false;
	*out = (net_reply_t){ .buf = p->buf, .len = p->len, .sent = p->sent, .due_ms = p->due_ms };
	return true;
}

static void
rtu_reply_sent(void* actx, net_stream_conn_t* conn, u32 n)
{
	pending_response_t* p = &rtu_conn(conn)->framer.pending;

	(void)actx;
	p->sent += n;
	if (p->sent >= p->len)
		pending_response_clear(p);
}

static bool
rtu_close_requested(void* actx, net_stream_conn_t* conn)
{
	(void)actx;
	return rtu_conn(conn)->framer.fault_disconnect;
}

static const net_proto_t rtu_tcp_proto = {
	.name		 = "rtu",
	.open		 = rtu_open,
	.close		 = rtu_close,
	.rx_room	 = rtu_rx_room,
	.feed		 = rtu_feed,
	.eof		 = rtu_eof,
	.deadline	 = rtu_deadline,
	.tick		 = rtu_tick,
	.busy		 = rtu_busy,
	.reply		 = rtu_reply,
	.reply_sent	 = rtu_reply_sent,
	.close_requested = rtu_close_requested,
};

static void
rtu_tcp_log_startup(const rtu_tcp_server_options_t* options, u32 gap_ms)
{
	if (options->frame_gap_ms > 0)
		LOG_INFO("RTU-over-TCP listening on %s:%u (%u device%s), frame gap %u ms (override). Ctrl-C to stop.",
			 options->bind_address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s", gap_ms);
	else if (options->baud > 0)
		LOG_INFO("RTU-over-TCP listening on %s:%u (%u device%s), baud %u, t3.5 %u us (frame gap %u ms). Ctrl-C to stop.",
			 options->bind_address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s", options->baud, rtu_t35_us(options->baud), gap_ms);
	else
		LOG_INFO("RTU-over-TCP listening on %s:%u (%u device%s), frame gap %u ms (default; baud unknown). Ctrl-C to stop.",
			 options->bind_address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s", gap_ms);
}

s32
rtu_tcp_server_step(rtu_tcp_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;
	return net_stream_step(&server->stream, max_wait_ms);
}

void
rtu_tcp_server_stop(rtu_tcp_server_t* server)
{
	server->stop = 1;
}

elk_result_t
rtu_tcp_server_init(rtu_tcp_server_t* server, const rtu_tcp_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	server->gap_ms = rtu_effective_gap_ms(options->frame_gap_ms, options->baud);
	net_stream_init(&server->stream, &rtu_tcp_proto, server, &server->conns[0].stream,
			ARRAY_COUNT(server->conns), sizeof(server->conns[0]), options->idle_timeout_ms,
			options->obs);
	rng_seed(&server->rng, options->seed);
	rtu_tcp_init_ctx(server);
	for (u32 i = 0; i < ARRAY_COUNT(server->conns); i++)
		rtu_framer_init(&server->conns[i].framer);

	if (net_stream_listen(&server->stream, options->bind_address, options->port) < 0)
		return ELK_ERR_LISTEN;
	rtu_tcp_log_startup(options, server->gap_ms);
	return ELK_OK;
}

void
rtu_tcp_server_close(rtu_tcp_server_t* server)
{
	bool was_listening = net_stream_listening(&server->stream);

	net_stream_close(&server->stream);
	if (was_listening)
		LOG_INFO("RTU-over-TCP stopped");
}

elk_result_t
rtu_tcp_server_run(rtu_tcp_server_t* server, const rtu_tcp_server_options_t* options)
{
	elk_result_t	rc = rtu_tcp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = rtu_tcp_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	rtu_tcp_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
