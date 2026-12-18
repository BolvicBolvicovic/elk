/**
 * @file
 * @brief Modbus TCP (MBAP) server, optionally TLS-wrapped: joins the MBAP adapter (mbap_adapter.c) and the TCP stream medium.
 */
#define _GNU_SOURCE
#include "util/step.h"
#include "proto/tcp_server.h"
#include "net/net_obs.h"
#include "net/net_tcp_stream.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

s32
tcp_server_step(tcp_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->adapter.options.obs, server->stop))
		return STEP_DONE;
	return net_stream_step(&server->stream, max_wait_ms);
}

void
tcp_server_stop(tcp_server_t* server)
{
	server->stop = 1;
}

elk_result_t
tcp_server_init(tcp_server_t* server, const proto_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	mbap_adapter_init(&server->adapter, options);
	net_stream_init(&server->stream, mbap_adapter_proto(), &server->adapter, server->adapter.conns,
			ARRAY_COUNT(server->adapter.conns), sizeof(server->adapter.conns[0]), options->idle_timeout_ms,
			options->obs);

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
	if (net_stream_listen(&server->stream, options->address, options->port) < 0)
	{
		tcp_server_close(server);
		return ELK_ERR_LISTEN;
	}

	LOG_INFO("listening on %s:%u (%u device%s). Ctrl-C to stop.", options->address,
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
tcp_server_run(tcp_server_t* server, const proto_server_options_t* options)
{
	elk_result_t	rc = tcp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = tcp_server_step(server, -1)) == STEP_CONTINUE)
		;
	tcp_server_close(server);
	return step == STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
