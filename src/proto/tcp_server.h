/**
 * @file
 * @brief Modbus TCP (MBAP) server, optionally TLS-wrapped.
 */
#ifndef TCP_SERVER_H
#define TCP_SERVER_H

#include "modbus/mbap.h"
#include "proto/proto_common.h"
#include "net/net_tcp_stream.h"
#include "net/net_tls.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct elk_device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct tcp_server_options_t tcp_server_options_t;
typedef struct tcp_conn_t tcp_conn_t;
typedef struct tcp_server_t tcp_server_t;

/** @brief Limits of the Modbus TCP server. */
enum
{
	TCP_SERVER_MAX_CONNECTIONS = 32,
};

/**
 * @brief What the server needs to run.
 *
 * Devices are borrowed, not copied.
 */
struct tcp_server_options_t
{
	const char*	bind_address;
	u16		port;
	u32		seed;
	u32		idle_timeout_ms;	/**< close idle connections after N ms; 0 = disabled */
	bool		tls_enabled;		/**< wrap MBAP in TLS; borrowed settings from config_t */
	u32		tls_handshake_timeout_ms; /**< TLS only: close handshakes older than this; 0 = disabled */
	net_tls_config_t tls;		/**< borrowed TLS settings, used when tls_enabled */
	device_t**	devices;
	u32		device_count;
	net_obs_t*	obs;		/**< metrics, request logs, HTTP endpoint; NULL = none */
};

/**
 * @brief One client connection: the medium's connection (with its TLS session) and the MBAP
 *        adapter state.
 *
 * A connection handles one request at a time: while a response is waiting to be sent (tx_len >
 * 0) or a gateway device's request is upstream (`forward` not idle) no new request is read.
 */
struct tcp_conn_t
{
	net_stream_conn_t	stream;
	u8			rx[MBAP_MAX_FRAME];
	u32			rx_len;
	u8			tx[MBAP_MAX_FRAME];
	u32			tx_len;
	u32			tx_sent;
	u64			tx_due_ms;	/**< do not send before this time (delay fault) */
	net_forward_t		forward;	/**< the request a gateway device sent to its remote, if any */
	bool			close_req;	/**< the handled request asks to drop the connection */
	net_close_reason_t	close_reason;	/**< why, once close_req is set */
};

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
	tcp_server_options_t	options;
	net_tls_ctx_t		tls;		/**< ssl_ctx is NULL when TLS is off */
	net_stream_t		stream;
	rng_t			rng;
	tcp_conn_t		conns[TCP_SERVER_MAX_CONNECTIONS];
	os_stop_flag_t	stop;
};

/**
 * @brief Resets *server, sets up TLS (if enabled) and the listener.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if it could not start (nothing is left open then).
 */
elk_result_t	tcp_server_init(tcp_server_t* server, const tcp_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the server's own next
 *        deadline, at most 1 s; 0 = nonblocking).
 *
 * A delayed response never stalls other clients. Returns ELK_STEP_CONTINUE, or ELK_STEP_DONE
 * once tcp_server_stop was called.
 */
s32	tcp_server_step(tcp_server_t* server, s32 max_wait_ms);

/**
 * @brief Asks the server to finish; only sets a flag, so it is safe from a signal handler or
 *        another thread.
 *
 * The next step returns ELK_STEP_DONE.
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
elk_result_t	tcp_server_run(tcp_server_t* server, const tcp_server_options_t* options);

#endif
