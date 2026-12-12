/**
 * @file
 * @brief Modbus RTU server on a serial-like byte stream.
 */
#ifndef RTU_SERVER_H
#define RTU_SERVER_H

#include "proto/proto_common.h"
#include "net/net_serial_stream.h"
#include "proto/rtu_framer.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct elk_device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct rtu_conn_t rtu_conn_t;
typedef struct rtu_server_t rtu_server_t;

/** @brief The state of the serial line as seen by the RTU adapter: the framer holds receive buffer, reply and gateway forward. */
struct rtu_conn_t
{
	net_conn_t		head;		/**< first member, for the medium */
	rtu_framer_t		framer;
};

/**
 * @brief All state of one RTU server; the caller owns the storage and keeps it at a stable
 *        address between init and close.
 *
 * No global state. The line itself (fd, wait, reads, writes, reply pacing, the RS-485 RTS
 * turnaround) is the serial stream medium `line` (net_serial_stream.h); this file is its RTU
 * adapter.
 */
struct rtu_server_t
{
	proto_server_options_t	options;
	rtu_framer_ctx_t	ctx;
	rng_t			rng;
	rtu_conn_t		conn;
	net_serial_t		line;
	u32			gap_ms;		/**< effective t3.5 in ms (rtu_effective_gap_ms()) */
	bool			open;
	os_stop_flag_t		stop;
};

/**
 * @brief Resets *server for options->fd (borrowed, not closed).
 *
 * Returns ELK_OK.
 */
elk_result_t	rtu_server_init(rtu_server_t* server, const proto_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the next frame/response
 *        deadline, at most 1 s; 0 = nonblocking).
 *
 * Returns ELK_STEP_CONTINUE; ELK_STEP_DONE after rtu_server_stop or when the peer closed the
 * fd; ELK_STEP_ERROR if poll failed.
 */
s32	rtu_server_step(rtu_server_t* server, s32 max_wait_ms);

/**
 * @brief async-signal-safe; only sets a flag.
 *
 * The next step returns ELK_STEP_DONE.
 */
void	rtu_server_stop(rtu_server_t* server);

/**
 * @brief Ends the session (the fd stays the caller's).
 *
 * Idempotent.
 */
void	rtu_server_close(rtu_server_t* server);

/**
 * @brief Init, step until stopped, close; no signal handlers are installed.
 *
 * Returns ELK_OK after a clean stop, the failure of the init, or ELK_ERR_IO if a wait failed.
 */
elk_result_t	rtu_server_run(rtu_server_t* server, const proto_server_options_t* options);

#endif
