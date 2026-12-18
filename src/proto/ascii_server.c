/**
 * @file
 * @brief Modbus ASCII server on a byte stream: joins the ASCII adapter (ascii_adapter.c) and a medium.
 *
 * ASCII frames are delimited by CR LF, so unlike RTU there is no inter-frame silence timing.
 * Complete frames are dispatched as soon as the terminator arrives, including several frames
 * delivered in one read(). A partial frame with no further bytes for one second is dropped so
 * it cannot corrupt a later request.
 */
#define _GNU_SOURCE
#include "util/step.h"
#include "proto/ascii_server.h"
#include "net/net_obs.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

s32
ascii_server_step(ascii_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->adapter.options.obs, server->stop))
		return STEP_DONE;
	return server->adapter.options.link == PROTO_LINK_TCP ?
	       net_stream_step(&server->stream, max_wait_ms) :
	       net_serial_step(&server->line, max_wait_ms);
}

void
ascii_server_stop(ascii_server_t* server)
{
	server->stop = 1;
}

elk_result_t
ascii_server_init(ascii_server_t* server, const proto_server_options_t* options)
{
	ascii_adapter_t* adapter;

	memset(server, 0, sizeof(*server));
	adapter = &server->adapter;
	ascii_adapter_init(adapter, options);
	if (options->link == PROTO_LINK_TCP)
	{
		net_stream_init(&server->stream, ascii_adapter_proto(adapter), adapter, adapter->conns,
				ARRAY_COUNT(adapter->conns), sizeof(adapter->conns[0]), options->idle_timeout_ms,
				options->obs);
		if (net_stream_listen(&server->stream, options->address, options->port) < 0)
			return ELK_ERR_LISTEN;
		LOG_INFO("ASCII-over-TCP listening on %s:%u (%u device%s). Ctrl-C to stop.",
			 options->address, options->port, options->device_count,
			 options->device_count == 1 ? "" : "s");
		return ELK_OK;
	}
	net_serial_init(&server->line, ascii_adapter_proto(adapter), adapter, &adapter->conns[0], options->fd,
			&options->rs485, options->baud, options->char_bits, 0, options->obs);
	LOG_INFO("ASCII listening on fd %d (%u device%s). Ctrl-C to stop.",
		 options->fd, options->device_count, options->device_count == 1 ? "" : "s");
	server->open = true;
	return ELK_OK;
}

void
ascii_server_close(ascii_server_t* server)
{
	if (server->adapter.options.link == PROTO_LINK_TCP)
	{
		bool was_listening = net_stream_listening(&server->stream);

		net_stream_close(&server->stream);
		if (was_listening)
			LOG_INFO("ASCII-over-TCP stopped");
		return;
	}
	if (!server->open)
		return;
	server->open = false;
	net_serial_close(&server->line);
	LOG_INFO("ASCII stopped");
}

elk_result_t
ascii_server_run(ascii_server_t* server, const proto_server_options_t* options)
{
	elk_result_t	rc = ascii_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = ascii_server_step(server, -1)) == STEP_CONTINUE)
		;
	ascii_server_close(server);
	return step == STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
