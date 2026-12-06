/**
 * @file
 * @brief Modbus ASCII server on a serial-like byte stream.
 */
#ifndef ASCII_SERVER_H
#define ASCII_SERVER_H

#include "modbus/ascii.h"
#include "proto/proto_common.h"
#include "net/net_serial_stream.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct elk_device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct ascii_server_options_t ascii_server_options_t;
typedef struct ascii_conn_t ascii_conn_t;
typedef struct ascii_server_t ascii_server_t;

/**
 * @brief Options for serving Modbus ASCII over a serial-like file descriptor.
 *
 * The fd is borrowed (not closed by the server). It should be connected to a PTY, serial port,
 * socketpair, or similar bidirectional byte stream. ASCII framing is delimiter-based (CRLF),
 * so there is no frame-gap or t1.5 setting here; baud and char_bits only date the end of a reply
 * under RS485_RTS.
 */
struct ascii_server_options_t
{
	int		fd;
	u32		seed;
	u32		baud;		/**< serial line speed, only for the air time of a reply under RS485_RTS; 0 = unknown */
	os_rs485_t	rs485;		/**< only RS485_RTS is acted on here (the driver mode is set when the port opens) */
	u32		char_bits;	/**< line bits per character (serial_char_bits()); with baud, the air time of a reply under RS485_RTS */
	device_t**	devices;
	u32		device_count;
	net_obs_t*	obs;		/**< metrics, request logs, HTTP endpoint; NULL = none */
};

/** @brief The state of the serial line as seen by the ASCII adapter: receive buffer, reply, gateway forward. */
struct ascii_conn_t
{
	net_stream_conn_t	stream;		/**< first member, for the medium */
	u8			rx[MODBUS_ASCII_MAX_FRAME];
	u32			rx_len;
	u64			last_rx_ms;
	pending_response_t	pending;
	net_forward_t		forward;	/**< the request a gateway device sent to its remote, if any; frames received meanwhile are ignored */
};

/**
 * @brief All state of one ASCII server; the caller owns the storage and keeps it at a stable
 *        address between init and close.
 *
 * No global state. The line itself (fd, wait, reads, writes, the RS-485 RTS turnaround) is the
 * serial stream medium `line` (net_serial_stream.h); this file is its ASCII adapter.
 */
struct ascii_server_t
{
	ascii_server_options_t	options;
	rng_t			rng;
	ascii_conn_t		conn;
	net_serial_t		line;
	bool			open;
	os_stop_flag_t		stop;
};

/**
 * @brief Resets *server for options->fd (borrowed, not closed).
 *
 * Returns ELK_OK.
 */
elk_result_t	ascii_server_init(ascii_server_t* server, const ascii_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the next response
 *        deadline, at most 1 s; 0 = nonblocking).
 *
 * Returns ELK_STEP_CONTINUE; ELK_STEP_DONE after ascii_server_stop or when the peer closed the
 * fd; ELK_STEP_ERROR if poll failed.
 */
s32	ascii_server_step(ascii_server_t* server, s32 max_wait_ms);

/**
 * @brief async-signal-safe; only sets a flag.
 *
 * The next step returns ELK_STEP_DONE.
 */
void	ascii_server_stop(ascii_server_t* server);

/**
 * @brief Ends the session (the fd stays the caller's).
 *
 * Idempotent.
 */
void	ascii_server_close(ascii_server_t* server);

/**
 * @brief Init, step until stopped, close; no signal handlers are installed.
 *
 * Returns ELK_OK after a clean stop, the failure of the init, or ELK_ERR_IO if a wait failed.
 */
elk_result_t	ascii_server_run(ascii_server_t* server, const ascii_server_options_t* options);

#endif
