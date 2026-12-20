/**
 * @file
 * @brief MQTT broker server, optionally TLS-wrapped: joins the broker adapter (broker_adapter.h) and the TCP stream medium.
 */
#ifndef MQTT_BROKER_SERVER_H
#define MQTT_BROKER_SERVER_H

#include "elk.h"
#include "mqtt/broker_adapter.h"
#include "net/net_tcp_stream.h"
#include "net/net_tls.h"
#include "os/os_console.h"
#include "vlib/arena.h"
#include "vlib/c_types.h"

typedef struct mqtt_broker_server_options_t mqtt_broker_server_options_t;
typedef struct mqtt_broker_server_t mqtt_broker_server_t;

/** @brief Where the broker listens and how it serves; the strings are borrowed for the call of init. */
struct mqtt_broker_server_options_t
{
	const char*		address;
	u16			port;		/**< 0 = the OS picks one (read it back with mqtt_broker_server_port()) */
	u32			idle_timeout_ms;	/**< close a client silent for this long; 0 = off (the keep-alive still applies) */
	bool			tls_enabled;
	u32			tls_handshake_timeout_ms;
	net_tls_config_t	tls;
	mqtt_broker_options_t	broker;		/**< the login and the observability of the sessions */
};

/**
 * @brief All state of one MQTT broker: the TCP stream medium (which also does TLS), the adapter and
 *        its sessions (in an arena taken at init and released at close).
 *
 * The caller owns the storage and keeps it at a stable address between mqtt_broker_server_init and
 * mqtt_broker_server_close. No process-global state.
 */
struct mqtt_broker_server_t
{
	mqtt_broker_adapter_t	adapter;
	net_tls_ctx_t		tls;		/**< ssl_ctx is NULL when TLS is off */
	net_stream_t		stream;
	os_stop_flag_t		stop;
	arena_t*		arena;		/**< holds the sessions */
};

/**
 * @brief Resets *server, sets up TLS (if enabled) and the listener.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if it could not start (nothing is left open then).
 */
elk_result_t	mqtt_broker_server_init(mqtt_broker_server_t* server, const mqtt_broker_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the server's own next
 *        deadline, at most 1 s; 0 = nonblocking). Returns STEP_CONTINUE, or STEP_DONE once
 *        mqtt_broker_server_stop was called.
 */
s32	mqtt_broker_server_step(mqtt_broker_server_t* server, s32 max_wait_ms);

/** @brief Asks the server to finish; only sets a flag, so it is safe from a signal handler or another thread. */
void	mqtt_broker_server_stop(mqtt_broker_server_t* server);

/** @brief Closes the clients, the listener, TLS and the sessions' arena; idempotent after init. */
void	mqtt_broker_server_close(mqtt_broker_server_t* server);

/** @brief The port the listener is bound to (what the OS picked for port 0), or 0 when it is not listening. */
u16	mqtt_broker_server_port(const mqtt_broker_server_t* server);

#endif
