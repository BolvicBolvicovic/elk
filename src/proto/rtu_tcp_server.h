/**
 * @file
 * @brief Modbus RTU server over TCP connections.
 */
#ifndef RTU_TCP_SERVER_H
#define RTU_TCP_SERVER_H

#include "proto/proto_common.h"
#include "net/net_tcp_stream.h"
#include "proto/rtu_framer.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct elk_device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct rtu_tcp_server_options_t rtu_tcp_server_options_t;
typedef struct rtu_tcp_conn_t rtu_tcp_conn_t;
typedef struct rtu_tcp_server_t rtu_tcp_server_t;

/** @brief Limits of the RTU-over-TCP server. */
enum
{
	RTU_TCP_MAX_CONNECTIONS = 32,
};

/**
 * @brief Modbus RTU-over-TCP server options.
 *
 * Devices are borrowed, not copied. RTU frames (addr+PDU+CRC) are transported over TCP
 * connections. frame_gap_ms/baud follow the same RTU timing rules as the byte-stream RTU
 * server. strict_t15 is intentionally not supported for RTU-over-TCP: TCP read() boundaries do
 * not reflect UART character timing. broadcast_execute runs unit-0 requests on every device
 * without a response.
 */
struct rtu_tcp_server_options_t
{
	const char*	bind_address;
	u16		port;
	u32		seed;
	u32		idle_timeout_ms;
	u32		frame_gap_ms;
	u32		baud;
	bool		broadcast_execute; /**< opt-in: execute unit-0 requests on all devices */
	device_t**	devices;
	u32		device_count;
	net_obs_t*	obs;		/**< metrics, request logs, HTTP endpoint; NULL = none */
};

/** @brief One RTU-over-TCP client: the medium's connection and the RTU framer (adapter state). */
struct rtu_tcp_conn_t
{
	net_stream_conn_t	stream;
	rtu_framer_t		framer;
};

/**
 * @brief All state of one RTU-over-TCP server: the TCP stream medium plus the RTU adapter
 *        (its ops are in rtu_tcp_server.c, `actx` is this struct); the caller owns the storage and keeps it at a
 *        stable address between init and close.
 */
struct rtu_tcp_server_t
{
	rtu_tcp_server_options_t	options;
	rtu_framer_ctx_t		ctx;
	net_stream_t			stream;
	u32				gap_ms;
	rng_t				rng;
	rtu_tcp_conn_t			conns[RTU_TCP_MAX_CONNECTIONS];
	os_stop_flag_t		stop;
};

/**
 * @brief Resets *server and opens the listener.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if it could not start.
 */
elk_result_t	rtu_tcp_server_init(rtu_tcp_server_t* server, const rtu_tcp_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the next deadline, at
 *        most 1 s; 0 = nonblocking).
 *
 * Returns ELK_STEP_CONTINUE, or ELK_STEP_DONE after rtu_tcp_server_stop.
 */
s32	rtu_tcp_server_step(rtu_tcp_server_t* server, s32 max_wait_ms);

/**
 * @brief async-signal-safe; only sets a flag.
 *
 * The next step returns ELK_STEP_DONE.
 */
void	rtu_tcp_server_stop(rtu_tcp_server_t* server);

/**
 * @brief Closes clients and the listener.
 *
 * Idempotent after init.
 */
void	rtu_tcp_server_close(rtu_tcp_server_t* server);

/**
 * @brief Init, step until stopped, close; no signal handlers are installed.
 *
 * Returns ELK_OK after a clean stop, the failure of the init, or ELK_ERR_IO if a wait failed.
 */
elk_result_t	rtu_tcp_server_run(rtu_tcp_server_t* server, const rtu_tcp_server_options_t* options);

#endif
