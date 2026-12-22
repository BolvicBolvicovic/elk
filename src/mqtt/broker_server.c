/**
 * @file
 * @brief MQTT broker server, optionally TLS-wrapped: joins the broker adapter and the TCP stream medium; see broker_server.h.
 */
#define _GNU_SOURCE
#include "mqtt/broker_server.h"
#include "net/net_obs.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "util/log.h"
#include "util/step.h"
#include "vlib/macros.h"
#include <string.h>

s32
mqtt_broker_server_step(mqtt_broker_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->adapter.options.obs, server->stop))
		return STEP_DONE;
	/* The devices move on their own: sample them every step, and often enough while someone listens. */
	mqtt_broker_adapter_poll(&server->adapter, os_now_ms());
	if (mqtt_broker_adapter_subscribed(&server->adapter) &&
	    (max_wait_ms < 0 || max_wait_ms > MQTT_BROKER_POLL_MS))
		max_wait_ms = MQTT_BROKER_POLL_MS;
	{
		int	due = mqtt_broker_adapter_wait_ms(&server->adapter, os_now_ms());	/* a delayed will */

		if (due >= 0 &&
		    (max_wait_ms < 0 || max_wait_ms > due))
			max_wait_ms = due;
	}
	return net_stream_step(&server->stream, max_wait_ms);
}

void
mqtt_broker_server_stop(mqtt_broker_server_t* server)
{
	server->stop = 1;
}

elk_result_t
mqtt_broker_server_init(mqtt_broker_server_t* server, const mqtt_broker_server_options_t* options)
{
	mqtt_session_t*	sessions;

	memset(server, 0, sizeof(*server));
	server->stream.pool.listen_fd = OS_SOCKET_INVALID;	/* a close before the medium is set up must not close fd 0 */
	server->arena = ARENA_ALLOC();
	sessions = server->arena ? ARENA_PUSH_ARRAY_ALIGNED(server->arena, mqtt_session_t, MQTT_BROKER_SESSIONS, 8) : NULL;
	if (!sessions)
	{
		LOG_WARN("mqtt broker: out of memory for its sessions");
		mqtt_broker_server_close(server);
		return ELK_ERR_LISTEN;
	}
	if (!mqtt_broker_adapter_init(&server->adapter, &options->broker, sessions, MQTT_BROKER_SESSIONS))
	{
		mqtt_broker_server_close(server);
		return ELK_ERR_LISTEN;
	}
	server->adapter.stored = ARENA_PUSH_ARRAY_ALIGNED(server->arena, mqtt_retained_t, MQTT_BROKER_RETAINED, 8);
	if (!server->adapter.stored)
	{
		LOG_WARN("mqtt broker: out of memory for its retained messages");
		mqtt_broker_server_close(server);
		return ELK_ERR_LISTEN;
	}
	memset(server->adapter.stored, 0, MQTT_BROKER_RETAINED * sizeof(*server->adapter.stored));
	server->adapter.kept = ARENA_PUSH_ARRAY_ALIGNED(server->arena, mqtt_kept_t, MQTT_BROKER_KEPT, 8);
	if (!server->adapter.kept)
	{
		LOG_WARN("mqtt broker: out of memory for its kept sessions");
		mqtt_broker_server_close(server);
		return ELK_ERR_LISTEN;
	}
	memset(server->adapter.kept, 0, MQTT_BROKER_KEPT * sizeof(*server->adapter.kept));
	net_stream_init(&server->stream, mqtt_broker_adapter_proto(), &server->adapter, sessions, MQTT_BROKER_SESSIONS,
			sizeof(sessions[0]), options->idle_timeout_ms, options->broker.obs);
	if (options->tls_enabled &&
	    !net_tls_ctx_init(&server->tls, &options->tls))
	{
		LOG_WARN("cannot configure TLS: %s", server->tls.error);
		mqtt_broker_server_close(server);
		return ELK_ERR_LISTEN;
	}
	if (server->tls.ssl_ctx)
		net_stream_set_tls(&server->stream, &server->tls, options->tls_handshake_timeout_ms);
	if (net_stream_listen(&server->stream, options->address, options->port) < 0)
	{
		mqtt_broker_server_close(server);
		return ELK_ERR_LISTEN;
	}
	LOG_INFO("mqtt broker listening on %s:%u%s. Ctrl-C to stop.", options->address,
		 mqtt_broker_server_port(server), server->tls.ssl_ctx ? " (TLS)" : "");
	return ELK_OK;
}

void
mqtt_broker_server_close(mqtt_broker_server_t* server)
{
	bool	was_listening = net_stream_listening(&server->stream);

	server->adapter.closing = true;
	net_stream_close(&server->stream);
	mqtt_broker_adapter_close(&server->adapter);
	net_tls_ctx_close(&server->tls);
	if (server->arena)
		arena_release(server->arena);
	server->arena = NULL;
	if (was_listening)
		LOG_INFO("mqtt broker stopped");
}

u16
mqtt_broker_server_port(const mqtt_broker_server_t* server)
{
	return net_stream_listening(&server->stream) ? os_socket_port(server->stream.pool.listen_fd) : 0;
}
