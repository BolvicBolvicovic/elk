#define _GNU_SOURCE
#include "proto/rtu_server.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "net/net_serial_stream.h"
#include "proto/rtu_framer.h"
#include "os/os_serial.h"
#include "util/log.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <string.h>

/**
 * @file
 * @brief Modbus RTU server on a serial-like byte stream.
 *
 * PTY/pipe fds have no baud rate or UART character timing, so true Modbus RTU t3.5/t1.5 cannot
 * be observed from read() boundaries alone. When baud is known (config or tty), derive t3.5 per Modbus spec. Optional strict_t15 enables
 * a best-effort intra-frame t1.5 discard heuristic on read() boundaries in baud-derived auto
 * mode. Otherwise fall back to a fixed conservative silence gap. frame_gap_ms remains an
 * explicit inter-frame override for compatibility and deterministic testing.
 *
 * With char_timing (and a baud) the receive side dates every character instead of every read()
 * (rtu_framer_rx_chars), and a handle that is not a real serial port (PTY, socket, host fd) gets
 * its replies paced at the line rate, one character per 11 bit times, by the serial stream medium.
 * The line itself (wait, reads, writes, hang-up, RS-485 RTS) belongs to that medium
 * (net_serial_stream.h); this file is its RTU adapter, the framing is rtu_framer.c.
 */

static void
rtu_server_init_ctx(rtu_server_t* server)
{
	server->ctx = (rtu_framer_ctx_t){
		.devices = server->options.devices,
		.device_count = server->options.device_count,
		.rng = &server->rng,
		.frame_gap_ms = server->options.frame_gap_ms,
		.baud = server->options.baud,
		.strict_t15 = server->options.strict_t15,
		.char_timing = server->options.char_timing && server->options.baud > 0,
		.broadcast_execute = server->options.broadcast_execute,
		.peer = NULL,
		.obs = server->options.obs,
	};
}

static inline rtu_conn_t*
rtu_conn(net_stream_conn_t* conn)
{
	return (rtu_conn_t*)conn;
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
	rtu_conn_t* c = rtu_conn(conn);

	(void)actx;
	net_forward_cancel(&c->framer.forward);
	rtu_framer_init(&c->framer);
}

static u32
rtu_rx_room(void* actx, net_stream_conn_t* conn)
{
	const rtu_server_t*	server = actx;
	const rtu_framer_t*	f      = &rtu_conn(conn)->framer;
	u32			room   = f->rx_len >= sizeof(f->rx) ?
					 (u32)sizeof(f->rx) - (MODBUS_RTU_MAX_FRAME - 1) :
					 (u32)sizeof(f->rx) - f->rx_len;

	/* A full buffer keeps its newest bytes, see rtu_feed(). Character timing takes one frame at a time. */
	return server->ctx.char_timing ? MIN(room, (u32)MODBUS_RTU_MAX_FRAME) : room;
}

static void
rtu_feed(void* actx, net_stream_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	rtu_server_t*	server = actx;
	rtu_framer_t*	f      = &rtu_conn(conn)->framer;

	if (f->rx_len >= sizeof(f->rx))
		rtu_framer_consume(f, f->rx_len - (MODBUS_RTU_MAX_FRAME - 1));
	rtu_framer_note_gap(f, &server->ctx, now_ms, now_us);
	if (server->ctx.char_timing)
	{
		rtu_framer_rx_chars(f, &server->ctx, data, n, now_ms, now_us);
		return;
	}
	n = MIN(n, (u32)sizeof(f->rx) - f->rx_len);
	memcpy(f->rx + f->rx_len, data, n);
	f->rx_len += n;
	f->last_rx_ms = now_ms;
	f->last_rx_us = now_us;
	f->have_rx = true;
	rtu_framer_on_new_data(f, &server->ctx, now_ms);
}

static void
rtu_eof(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	rtu_server_t*	server = actx;
	rtu_framer_t*	f      = &rtu_conn(conn)->framer;

	/* Busy: the rest is processed by tick() once the reply is out (or never, after a hang-up). */
	if (rtu_framer_busy(f) ||
	    !f->have_rx ||
	    f->rx_len == 0)
		return;
	rtu_framer_process(f, &server->ctx, now_ms);
}

static u64
rtu_deadline(void* actx, net_stream_conn_t* conn, u64 now_ms)
{
	const rtu_server_t*	server = actx;
	const rtu_framer_t*	f      = &rtu_conn(conn)->framer;

	if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
		return now_ms ? now_ms : 1;
	if (rtu_framer_busy(f))
		return 0;
	if (f->have_rx &&
	    f->rx_len > 0)
		return f->last_rx_ms + server->gap_ms;
	return 0;
}

static void
rtu_tick(void* actx, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	rtu_server_t*	server = actx;
	rtu_framer_t*	f      = &rtu_conn(conn)->framer;

	if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
		rtu_framer_forward_done(f, &server->ctx, now_ms, &f->forward);
	if (rtu_framer_gap_due(f, conn->read_closed, now_ms, server->gap_ms))
		rtu_framer_on_gap_due(f, &server->ctx, now_ms, now_us);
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
	(void)conn;
	return false;	/* a serial line has no connection to drop */
}

static const net_proto_t rtu_proto = {
	.name		 = "RTU",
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
rtu_log_startup(const rtu_server_options_t* options, u32 gap_ms)
{
	if (options->char_timing && options->baud > 0)
		LOG_INFO("RTU listening on fd %d (%u device%s), baud %u, character timing: t1.5 %u us, t3.5 %u us. Ctrl-C to stop.",
			 options->fd, options->device_count, options->device_count == 1 ? "" : "s",
			 options->baud, rtu_t15_us(options->baud),
			 options->frame_gap_ms > 0 ? options->frame_gap_ms * 1000 : rtu_t35_us(options->baud));
	else if (options->frame_gap_ms > 0)
		LOG_INFO("RTU listening on fd %d (%u device%s), frame gap %u ms (override). Ctrl-C to stop.",
			 options->fd, options->device_count, options->device_count == 1 ? "" : "s", gap_ms);
	else if (options->baud > 0)
		LOG_INFO("RTU listening on fd %d (%u device%s), baud %u, t3.5 %u us (frame gap %u ms). Ctrl-C to stop.",
			 options->fd, options->device_count, options->device_count == 1 ? "" : "s",
			 options->baud, rtu_t35_us(options->baud), gap_ms);
	else
		LOG_INFO("RTU listening on fd %d (%u device%s), frame gap %u ms (default; baud unknown). Ctrl-C to stop.",
			 options->fd, options->device_count, options->device_count == 1 ? "" : "s", gap_ms);
}

s32
rtu_server_step(rtu_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;
	return net_serial_step(&server->line, max_wait_ms);
}

void
rtu_server_stop(rtu_server_t* server)
{
	server->stop = 1;
}

elk_result_t
rtu_server_init(rtu_server_t* server, const rtu_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	rng_seed(&server->rng, options->seed);
	server->gap_ms = rtu_effective_gap_ms(options->frame_gap_ms, options->baud);
	rtu_server_init_ctx(server);
	/* A real serial port already takes one character time per byte; anything else is paced. */
	net_serial_init(&server->line, &rtu_proto, server, &server->conn.stream, options->fd, &options->rs485,
			options->baud, options->char_bits,
			server->ctx.char_timing && os_serial_baud(options->fd) == 0 ? rtu_char_us(options->baud) : 0,
			options->obs);
	rtu_log_startup(options, rtu_effective_gap_ms(options->frame_gap_ms, options->baud));
	server->open = true;
	return ELK_OK;
}

void
rtu_server_close(rtu_server_t* server)
{
	if (!server->open)
		return;
	server->open = false;
	net_serial_close(&server->line);
	LOG_INFO("RTU stopped");
}

elk_result_t
rtu_server_run(rtu_server_t* server, const rtu_server_options_t* options)
{
	elk_result_t	rc = rtu_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = rtu_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	rtu_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
