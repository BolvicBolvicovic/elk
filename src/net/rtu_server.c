#define _GNU_SOURCE
#include "net/rtu_server.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "net/net_common.h"
#include "net/net_obs.h"
#include "net/rtu_framer.h"
#include "os/os_serial.h"
#include "os/os_time.h"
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
 * its replies paced at the line rate, one character per 11 bit times, through the poll timeout.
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

static bool
read_available(rtu_server_t* server, u64 now_ms)
{
	s64	got;
	u64	now_us;
	rtu_framer_t*	f = &server->framer;

	if (server->read_closed)
		return false;
	if (f->rx_len >= sizeof(f->rx))
		rtu_framer_consume(f, f->rx_len - (MODBUS_RTU_MAX_FRAME - 1));

	now_us = os_now_us();
	rtu_framer_note_gap(f, &server->ctx, now_ms, now_us);

	if (f->forward.fwd.state != REMOTE_FORWARD_IDLE)
	{
		/* The bus is busy with a forwarded request: whatever arrives meanwhile is not answered. */
		u8 ignored[MODBUS_RTU_MAX_FRAME];

		got = os_serial_read(server->options.fd, ignored, sizeof(ignored));
		if (got > 0)
		{
			LOG_DEBUG("RTU: %lld byte(s) received while a forwarded request is upstream, ignored",
				  (long long)got);
			return true;
		}
	}
	else if (server->ctx.char_timing)
	{
		u8 chunk[MODBUS_RTU_MAX_FRAME];

		got = os_serial_read(server->options.fd, chunk, sizeof(chunk));
		if (got > 0)
		{
			rtu_framer_rx_chars(f, &server->ctx, chunk, (u32)got, now_ms, now_us);
			return true;
		}
	}
	else
		got = os_serial_read(server->options.fd, f->rx + f->rx_len, sizeof(f->rx) - f->rx_len);
	if (got == 0)
	{
		server->read_closed = true;
		return false;
	}
	if (got < 0)
	{
		if (os_retry())
			return true;
		server->read_closed = true;
		return false;
	}

	f->rx_len += (u32)got;
	f->last_rx_ms = now_ms;
	f->last_rx_us = now_us;
	f->have_rx = true;
	rtu_framer_on_new_data(f, &server->ctx, now_ms);
	return true;
}

static bool
write_pending(rtu_server_t* server)
{
	s64	sent = 0;
	u32	want;
	bool	manual = serial_rts_on(&server->rts);
	pending_response_t*	p = &server->framer.pending;

	if (!p->active)
		return true;
	if (p->due_ms > os_now_ms())
		return true;

	if (manual)
	{
		/* RTS goes up before the first byte; the frame is written once the delay has passed and
		 * the reply stays pending (no new request is handled) until RTS is released. */
		if (p->sent < p->len &&
		    server->rts.phase == RTS_IDLE)
			serial_rts_begin(&server->rts);
		if (serial_rts_advance(&server->rts) == RTS_IDLE)
		{
			pending_response_clear(p);
			server->tx_start_us = 0;
			return true;
		}
		if (p->sent >= p->len ||
		    server->rts.phase != RTS_SEND)
			return true;
	}

	want = p->len - p->sent;
	if (server->pace_tx)
	{
		/* Character j is on the wire from tx_start_us + j * t_char and complete one character
		 * time later, so only the characters whose time has passed may go out. */
		u64	now_us = os_now_us();
		u64	chr = rtu_char_us(server->options.baud);
		u64	allowed;

		if (server->tx_start_us == 0)
			server->tx_start_us = now_us;
		allowed = (now_us - server->tx_start_us) / chr;
		if (allowed <= p->sent)
			return true;
		want = MIN(want, (u32)(allowed - p->sent));
	}
	sent = os_serial_write(server->options.fd, p->buf + p->sent, want);
	if (sent < 0)
	{
		if (os_retry())
			return true;
		serial_rts_abort(&server->rts);
		return false;
	}

	p->sent += (u32)sent;
	if (p->sent >= p->len)
	{
		server->tx_start_us = 0;
		if (manual)
		{
			serial_rts_sent(&server->rts, p->len);
			if (serial_rts_advance(&server->rts) == RTS_IDLE)
				pending_response_clear(p);
		}
		else
			pending_response_clear(p);
	}
	return true;
}

static void
rtu_build_poll(const rtu_server_t* server, os_wait_entry_t* pfd, int* timeout,
	       u64 now_ms, u32 gap_ms)
{
	u64	due = 0;
	const rtu_framer_t* f = &server->framer;

	*timeout = 1000;
	*pfd = (os_wait_entry_t){ .fd = server->options.fd, .events = 0 };
	if (f->forward.fwd.state != REMOTE_FORWARD_IDLE)
	{
		/* Keep reading (and ignoring) while the remote answers. */
		if (!server->read_closed)
			pfd->events |= OS_WAIT_IN;
		if (f->forward.fwd.state == REMOTE_FORWARD_DONE)
			*timeout = 0;
		return;
	}
	if (f->pending.active)
	{
		if (f->pending.due_ms > now_ms)
		{
			*timeout = (int)(f->pending.due_ms - now_ms);
			return;
		}
		if (serial_rts_poll_ms(&server->rts) >= 0)
		{
			/* Turnaround in progress: wait for its deadline, or step now to spin the last stretch. */
			*timeout = serial_rts_poll_ms(&server->rts);
			if (*timeout == 0)
				pfd->events |= OS_WAIT_OUT;
			return;
		}
		if (server->pace_tx &&
		    server->tx_start_us != 0)
		{
			u64 now_us = os_now_us();
			u64 next = server->tx_start_us + (u64)(f->pending.sent + 1) * rtu_char_us(server->options.baud);

			if (next > now_us)
			{
				*timeout = (int)((next - now_us + 999) / 1000);
				return;
			}
		}
		pfd->events |= OS_WAIT_OUT;
		*timeout = 0;
		return;
	}

	if (server->read_closed)
	{
		*timeout = 0;
		return;
	}

	pfd->events |= OS_WAIT_IN;
	if (!f->have_rx || f->rx_len == 0)
		return;

	due = f->last_rx_ms + gap_ms;
	if (due > now_ms)
		*timeout = MIN(*timeout, (int)(due - now_ms));
	else
		*timeout = 0;
}

static bool
rtu_handle_hangup(rtu_server_t* server, u64 now_ms)
{
	rtu_framer_t* f = &server->framer;

	if (f->forward.fwd.state != REMOTE_FORWARD_IDLE)
	{
		net_forward_cancel(&f->forward);
		return false;
	}
	if (f->pending.active)
		return net_handle_hangup(&f->pending);
	if (server->read_closed)
		return false;

	server->read_closed = true;
	if (f->have_rx && f->rx_len > 0)
	{
		rtu_framer_process(f, &server->ctx, now_ms);
		if (f->forward.fwd.state != REMOTE_FORWARD_IDLE)
		{
			net_forward_cancel(&f->forward);
			return false;
		}
		if (f->pending.active)
			return net_handle_hangup(&f->pending);
	}
	return false;
}

static bool
rtu_handle_read_closed(rtu_server_t* server, u64 now_ms)
{
	rtu_framer_t* f = &server->framer;

	if (rtu_framer_busy(f))
		return true;
	if (f->have_rx && f->rx_len > 0)
	{
		rtu_framer_process(f, &server->ctx, now_ms);
		if (f->pending.active)
			return true;
	}
	return false;
}

static bool
rtu_handle_revents(rtu_server_t* server, u32 revents, u64 now_ms)
{
	if (revents & (OS_WAIT_ERR | OS_WAIT_INVAL))
		return false;
	if ((revents & OS_WAIT_OUT) && !write_pending(server))
		return false;
	if (revents & OS_WAIT_IN)
		(void)read_available(server, now_ms);
	if (revents & OS_WAIT_HUP)
		return rtu_handle_hangup(server, now_ms);
	if (server->read_closed)
		return rtu_handle_read_closed(server, now_ms);
	return true;
}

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

static inline void
rtu_process_gap_due(rtu_server_t* server, u64 now_ms)
{
	if (!rtu_framer_gap_due(&server->framer, server->read_closed, now_ms,
	    rtu_effective_gap_ms(server->options.frame_gap_ms, server->options.baud)))
		return;
	rtu_framer_on_gap_due(&server->framer, &server->ctx, now_ms, os_now_us());
}

s32
rtu_server_step(rtu_server_t* server, s32 max_wait_ms)
{
	os_wait_entry_t	pfd = { 0 };
	int		timeout = 0;
	u32		gap_ms = rtu_effective_gap_ms(server->options.frame_gap_ms, server->options.baud);
	u64		now_ms = os_now_ms();

	if (net_stop_requested(server->options.obs, server->stop))
		return MOGBUS_STEP_DONE;

	rtu_process_gap_due(server, now_ms);
	rtu_build_poll(server, &pfd, &timeout, now_ms, gap_ms);
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(server->options.obs, &pfd, 1, timeout) < 0)
	{
		if (os_interrupted() ||
		    net_poll_gathering(server->options.obs))
			return MOGBUS_STEP_CONTINUE;	/* the caller re-checks stop */
		LOG_WARN("RTU poll failed: %s", os_last_error_text());
		return MOGBUS_STEP_ERROR;
	}

	now_ms = os_now_ms();
	/* The wait hook has stepped the remotes: a forwarded reply that arrived is queued now. */
	if (server->framer.forward.fwd.state == REMOTE_FORWARD_DONE)
		rtu_framer_forward_done(&server->framer, &server->ctx, now_ms, &server->framer.forward);
	if (!rtu_handle_revents(server, pfd.revents, now_ms))
		return MOGBUS_STEP_DONE;
	rtu_process_gap_due(server, now_ms);
	return MOGBUS_STEP_CONTINUE;
}

void
rtu_server_stop(rtu_server_t* server)
{
	server->stop = 1;
}

mogbus_result_t
rtu_server_init(rtu_server_t* server, const rtu_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	rng_seed(&server->rng, options->seed);
	rtu_framer_init(&server->framer);
	rtu_server_init_ctx(server);
	/* A real serial port already takes one character time per byte; anything else is paced here. */
	server->pace_tx = server->ctx.char_timing && os_serial_baud(options->fd) == 0;
	serial_rts_init(&server->rts, options->fd, &options->rs485, options->baud, options->char_bits);
	rtu_log_startup(options, rtu_effective_gap_ms(options->frame_gap_ms, options->baud));
	server->open = true;
	return MOGBUS_OK;
}

void
rtu_server_close(rtu_server_t* server)
{
	if (!server->open)
		return;
	server->open = false;
	serial_rts_abort(&server->rts);
	net_forward_cancel(&server->framer.forward);
	LOG_INFO("RTU stopped");
}

mogbus_result_t
rtu_server_run(rtu_server_t* server, const rtu_server_options_t* options)
{
	mogbus_result_t	rc = rtu_server_init(server, options);
	s32		step;

	if (rc != MOGBUS_OK)
		return rc;
	while ((step = rtu_server_step(server, -1)) == MOGBUS_STEP_CONTINUE)
		;
	rtu_server_close(server);
	return step == MOGBUS_STEP_ERROR ? MOGBUS_ERR_IO : MOGBUS_OK;
}
