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
typedef struct rtu_server_options_t rtu_server_options_t;
typedef struct rtu_conn_t rtu_conn_t;
typedef struct rtu_server_t rtu_server_t;

/**
 * @brief Options for serving Modbus RTU over a serial-like file descriptor.
 *
 * The fd is borrowed (not closed by the server). It should be connected to a PTY, serial port,
 * socketpair, or similar bidirectional byte stream. frame_gap_ms, when non-zero, is an
 * explicit inter-frame silence override. Otherwise baud is used to derive Modbus RTU t3.5; if
 * baud is also 0, RTU_DEFAULT_FRAME_GAP_MS is used. strict_t15 enables best-effort intra-frame
 * t1.5 discard checks in baud-derived auto mode; it is opt-in because read() boundaries do not
 * reflect UART timing. char_timing models the UART instead (see rtu_framer_rx_chars()) and, on a
 * handle that is not a real serial port, paces replies at the line rate. broadcast_execute runs unit-0 requests on every device without a
 * response.
 */
struct rtu_server_options_t
{
	int		fd;
	u32		seed;
	u32		frame_gap_ms;	/**< explicit inter-frame silence override; 0 = auto */
	u32		baud;		/**< serial baud rate for RTU timing; 0 = unknown */
	bool		strict_t15;	/**< opt-in: discard partial frames on t1.5 gaps */
	bool		char_timing;	/**< opt-in: character-level t1.5/t3.5 and line-rate replies; needs baud, supersedes strict_t15 */
	bool		broadcast_execute; /**< opt-in: execute unit-0 requests on all devices */
	os_rs485_t	rs485;		/**< only RS485_RTS is acted on here (the driver mode is set when the port opens) */
	u32		char_bits;	/**< line bits per character (serial_char_bits()); with baud, the air time of a reply under RS485_RTS */
	device_t**	devices;
	u32		device_count;
	net_obs_t*	obs;		/**< metrics, request logs, HTTP endpoint; NULL = none */
};

/** @brief The state of the serial line as seen by the RTU adapter: the framer holds receive buffer, reply and gateway forward. */
struct rtu_conn_t
{
	net_stream_conn_t	stream;		/**< first member, for the medium */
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
	rtu_server_options_t	options;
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
elk_result_t	rtu_server_init(rtu_server_t* server, const rtu_server_options_t* options);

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
elk_result_t	rtu_server_run(rtu_server_t* server, const rtu_server_options_t* options);

#endif
