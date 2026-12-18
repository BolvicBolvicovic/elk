/**
 * @file
 * @brief Modbus RTU server on a byte stream: joins the RTU adapter (rtu_adapter.c) and a medium.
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
 */
#define _GNU_SOURCE
#include "util/step.h"
#include "proto/rtu_server.h"
#include "net/net_obs.h"
#include "os/os_serial.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

static void
rtu_tcp_log_startup(const proto_server_options_t* options, u32 gap_ms)
{
	if (options->frame_gap_ms > 0)
		LOG_INFO("RTU-over-TCP listening on %s:%u (%u device%s), frame gap %u ms (override). Ctrl-C to stop.",
			 options->address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s", gap_ms);
	else if (options->baud > 0)
		LOG_INFO("RTU-over-TCP listening on %s:%u (%u device%s), baud %u, t3.5 %u us (frame gap %u ms). Ctrl-C to stop.",
			 options->address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s", options->baud, rtu_t35_us(options->baud), gap_ms);
	else
		LOG_INFO("RTU-over-TCP listening on %s:%u (%u device%s), frame gap %u ms (default; baud unknown). Ctrl-C to stop.",
			 options->address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s", gap_ms);
}

static void
rtu_log_startup(const proto_server_options_t* options, u32 gap_ms)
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
	if (net_stop_requested(server->adapter.options.obs, server->stop))
		return STEP_DONE;
	return server->adapter.options.link == PROTO_LINK_TCP ?
	       net_stream_step(&server->stream, max_wait_ms) :
	       net_serial_step(&server->line, max_wait_ms);
}

void
rtu_server_stop(rtu_server_t* server)
{
	server->stop = 1;
}

elk_result_t
rtu_server_init(rtu_server_t* server, const proto_server_options_t* options)
{
	rtu_adapter_t* adapter;

	memset(server, 0, sizeof(*server));
	adapter = &server->adapter;
	rtu_adapter_init(adapter, options);
	if (options->link == PROTO_LINK_TCP)
	{
		net_stream_init(&server->stream, rtu_adapter_proto(adapter), adapter, adapter->conns,
				ARRAY_COUNT(adapter->conns), sizeof(adapter->conns[0]), options->idle_timeout_ms,
				options->obs);
		if (net_stream_listen(&server->stream, options->address, options->port) < 0)
			return ELK_ERR_LISTEN;
		rtu_tcp_log_startup(options, adapter->gap_ms);
		return ELK_OK;
	}
	/* A real serial port already takes one character time per byte; anything else is paced. */
	net_serial_init(&server->line, rtu_adapter_proto(adapter), adapter, &adapter->conns[0], options->fd,
			&options->rs485, options->baud, options->char_bits,
			adapter->ctx.char_timing && os_serial_baud(options->fd) == 0 ? rtu_char_us(options->baud) : 0,
			options->obs);
	rtu_log_startup(options, adapter->gap_ms);
	server->open = true;
	return ELK_OK;
}

void
rtu_server_close(rtu_server_t* server)
{
	if (server->adapter.options.link == PROTO_LINK_TCP)
	{
		bool was_listening = net_stream_listening(&server->stream);

		net_stream_close(&server->stream);
		if (was_listening)
			LOG_INFO("RTU-over-TCP stopped");
		return;
	}
	if (!server->open)
		return;
	server->open = false;
	net_serial_close(&server->line);
	LOG_INFO("RTU stopped");
}

elk_result_t
rtu_server_run(rtu_server_t* server, const proto_server_options_t* options)
{
	elk_result_t	rc = rtu_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = rtu_server_step(server, -1)) == STEP_CONTINUE)
		;
	rtu_server_close(server);
	return step == STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
