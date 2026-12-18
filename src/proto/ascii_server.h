/**
 * @file
 * @brief Modbus ASCII server on a byte stream: the ASCII adapter on a serial line, a PTY or a host fd, or on TCP connections.
 */
#ifndef ASCII_SERVER_H
#define ASCII_SERVER_H

#include "proto/ascii_adapter.h"
#include "proto/proto_common.h"
#include "net/net_serial_stream.h"
#include "net/net_tcp_stream.h"
#include "os/os_console.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct ascii_server_t ascii_server_t;

/**
 * @brief All state of one ASCII server: the ASCII adapter and the medium that drives it, chosen
 *        by `options.link`; the caller owns the storage and keeps it at a stable address between
 *        init and close.
 *
 * No global state. The framing is `adapter` (ascii_adapter.h, which knows no link); the line (fd,
 * wait, reads, writes, the RS-485 RTS turnaround) is the serial stream medium
 * (net_serial_stream.h), the sockets, accept and idle sweep are the TCP stream medium
 * (net_tcp_stream.h). This file only joins the two.
 */
struct ascii_server_t
{
	ascii_adapter_t		adapter;
	/** @brief The medium of the link: only the member of `adapter.options.link` is in use. */
	union
	{
		net_stream_t	stream;		/**< PROTO_LINK_TCP */
		net_serial_t	line;		/**< PROTO_LINK_SERIAL */
	};
	bool			open;		/**< serial: the session is open */
	os_stop_flag_t		stop;
};

/**
 * @brief Resets *server and starts it on `options->link`: the serial link takes options->fd
 *        (borrowed, not closed); TCP opens the listener.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if the TCP listener could not start.
 */
elk_result_t	ascii_server_init(ascii_server_t* server, const proto_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the next response
 *        deadline, at most 1 s; 0 = nonblocking).
 *
 * Returns STEP_CONTINUE; STEP_DONE after ascii_server_stop or, on a serial line, when the peer
 * closed the fd; STEP_ERROR if poll failed.
 */
s32	ascii_server_step(ascii_server_t* server, s32 max_wait_ms);

/**
 * @brief async-signal-safe; only sets a flag.
 *
 * The next step returns STEP_DONE.
 */
void	ascii_server_stop(ascii_server_t* server);

/**
 * @brief Ends the session: closes the TCP clients and listener, or releases the line (the fd
 *        stays the caller's).
 *
 * Idempotent.
 */
void	ascii_server_close(ascii_server_t* server);

/**
 * @brief Init, step until stopped, close; no signal handlers are installed.
 *
 * Returns ELK_OK after a clean stop, the failure of the init, or ELK_ERR_IO if a wait failed.
 */
elk_result_t	ascii_server_run(ascii_server_t* server, const proto_server_options_t* options);

#endif
