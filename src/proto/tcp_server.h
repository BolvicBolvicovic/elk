/**
 * @file
 * @brief Modbus TCP (MBAP) server, optionally TLS-wrapped.
 */
#ifndef TCP_SERVER_H
#define TCP_SERVER_H

#include "proto/mbap_adapter.h"
#include "proto/proto_common.h"
#include "net/net_tcp_stream.h"
#include "net/net_tls.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct tcp_server_t tcp_server_t;

/**
 * @brief All state of one Modbus TCP server: the TCP stream medium (which also does TLS) plus
 *        the MBAP adapter (its ops are in tcp_server.c, `actx` is this struct); the caller owns
 *        the storage and must keep it at a stable address between tcp_server_init and
 *        tcp_server_close.
 *
 * No process-global state.
 */
struct tcp_server_t
{
	mbap_adapter_t		adapter;
	net_tls_ctx_t		tls;		/**< ssl_ctx is NULL when TLS is off */
	net_stream_t		stream;
	os_stop_flag_t	stop;
};

/**
 * @brief Resets *server, sets up TLS (if enabled) and the listener.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if it could not start (nothing is left open then).
 */
elk_result_t	tcp_server_init(tcp_server_t* server, const proto_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the server's own next
 *        deadline, at most 1 s; 0 = nonblocking).
 *
 * A delayed response never stalls other clients. Returns STEP_CONTINUE, or STEP_DONE
 * once tcp_server_stop was called.
 */
s32	tcp_server_step(tcp_server_t* server, s32 max_wait_ms);

/**
 * @brief Asks the server to finish; only sets a flag, so it is safe from a signal handler or
 *        another thread.
 *
 * The next step returns STEP_DONE.
 */
void	tcp_server_stop(tcp_server_t* server);

/**
 * @brief Closes clients, the listener and TLS.
 *
 * Idempotent after init.
 */
void	tcp_server_close(tcp_server_t* server);

/**
 * @brief Init, step until stopped, close; no signal handlers are installed.
 *
 * Returns ELK_OK after a clean stop, the failure of the init, or ELK_ERR_IO if a wait failed.
 */
elk_result_t	tcp_server_run(tcp_server_t* server, const proto_server_options_t* options);

#endif
