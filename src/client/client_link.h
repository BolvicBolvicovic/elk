/**
 * @file
 * @brief Client link: a TCP, UDP or serial connection that carries bytes, whatever they mean.
 *
 * The link opens the connection (name resolution, connect, TLS handshake, serial open and RS-485
 * setup) one non-blocking step at a time and reads and writes bytes on it. It knows no framing: a
 * Modbus request, an MQTT packet or anything else is only bytes to it. Deadlines are the caller's.
 */
#ifndef CLIENT_LINK_H
#define CLIENT_LINK_H

#include "elk.h"
#include "net/net_tls.h"
#include "os/os_serial.h"
#include "os/os_socket.h"
#include "os/os_wait.h"
#include "util/rs485.h"
#include "util/serial_rts.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct client_link_t client_link_t;

/** @brief Sizes of a link. */
enum
{
	CLIENT_LINK_HOST_MAX  = 256,
	CLIENT_LINK_ADDR_MAX  = 4,
	CLIENT_LINK_PATH_MAX  = 128,
	CLIENT_LINK_ERROR_MAX = 256,
};

/** @brief Where the link is on its way up; every phase but IDLE and UP is advanced by client_link_step(). */
typedef enum
{
	CLIENT_LINK_IDLE,
	CLIENT_LINK_RESOLVE,		/* serial open, or name resolution */
	CLIENT_LINK_OPEN,		/* start connecting to addrs[addr_index] */
	CLIENT_LINK_CONNECTING,		/* waiting for the socket to become writable */
	CLIENT_LINK_HANDSHAKE,		/* TLS */
	CLIENT_LINK_UP,
} client_link_phase_t;

/** @brief What a step of the link came to. */
typedef enum
{
	CLIENT_LINK_PENDING,		/* not up yet: wait (client_link_wait()) and step again */
	CLIENT_LINK_CONNECTED,		/* up: bytes can flow */
	CLIENT_LINK_FAILED,		/* the text is in `error`; the link is closed */
} client_link_status_t;

/** @brief One link: the settings of its kind, the descriptor, the TLS session and the way up. */
struct client_link_t
{
	elk_link_t	kind;
	char		host[CLIENT_LINK_HOST_MAX];	/* tcp and udp */
	u16		port;
	char		path[CLIENT_LINK_PATH_MAX];	/* serial */
	u32		baud;
	u32		data_bits;
	elk_parity_t	parity;
	u32		stop_bits;
	bool		tls_enabled;
	os_rs485_t	rs485;
	os_addr_t	addrs[CLIENT_LINK_ADDR_MAX];	/* the literal, or what the last resolve returned */
	u32		addr_count;
	u32		addr_index;			/* the address being tried */
	bool		literal;			/* host is an IP literal: never resolved */
	net_tls_ctx_t	tls_ctx;
	net_tls_conn_t*	tls;				/* the session of the connected socket, or NULL */
	bool		tls_retry;			/* the last TLS read/write wants the socket first */
	char		tls_name[CLIENT_LINK_HOST_MAX];
	os_socket_t	sock;
	os_serial_t	ser;
	os_serial_t	slave;				/* unused PTY slave of os_serial_open() */
	serial_rts_t	rts;				/* RS485_RTS turnaround of the open serial line */
	u8		phase;				/* client_link_phase_t */
	u64		conn_deadline;			/* of the address being tried */
	char		error[CLIENT_LINK_ERROR_MAX];	/* the text of the last failure */
};

/**
 * @brief Prepares a link of the kind of @p options (tcp, udp or serial); nothing is opened yet.
 *
 * @p port is the port to use for a tcp or udp link (the caller knows what a default is for what it
 * speaks). A failure leaves its text in link->error.
 * @return ELK_OK, ELK_ERR_INVALID or ELK_ERR_UNSUPPORTED.
 */
elk_result_t	client_link_init(client_link_t* link, const elk_link_options_t* options, u16 port);

/** @brief Closes the link and releases its TLS context. */
void		client_link_release(client_link_t* link);

/** @brief True when bytes can flow. */
bool		client_link_up(const client_link_t* link);

/** @brief True for a link that keeps a connection (tcp); false for udp and serial. */
bool		client_link_is_stream(const client_link_t* link);

/** @brief Starts bringing the link up: the next client_link_step() calls make progress. */
void		client_link_begin(client_link_t* link);

/**
 * @brief Brings the link up by what is possible now, never blocking (a host name is resolved on the spot).
 * @param link The link.
 * @param deadline_ms Absolute time (os_now_ms()) the whole attempt must end at: each address gets an equal share.
 */
client_link_status_t	client_link_step(client_link_t* link, u64 deadline_ms);

/** @brief Closes the connection; the next client_link_begin() opens it again. */
void		client_link_close(client_link_t* link);

/** @brief Gives up on what is in flight: a stream is closed so a late reply is not misread, an RS-485 turnaround is dropped. */
void		client_link_cancel(client_link_t* link);

/** @brief Like os_socket_recv(): bytes, 0 at the end of the stream, -1 on error or when it would block (client_link_would_block()). */
s64		client_link_read(client_link_t* link, void* buf, u32 len);

/** @brief Like os_socket_send(): bytes written, -1 on error or when it would block. */
s64		client_link_write(client_link_t* link, const void* buf, u32 len);

/** @brief After a failed read or write: true when waiting for the descriptor is the answer. */
bool		client_link_would_block(const client_link_t* link);

/** @brief Text of the last failed read or write. */
const char*	client_link_error_text(const client_link_t* link);

/** @brief What to wait for after a would-block: what the TLS session asked for, else @p fallback. */
u32		client_link_events(const client_link_t* link, u32 fallback);

/** @brief The descriptor of the link, invalid when it has none. */
os_socket_t	client_link_fd(const client_link_t* link);

/**
 * @brief What the link waits for: the descriptor and events, and the link's own deadline when it has one.
 *
 * @p entry is always set; its fd is invalid when the link can be stepped at once. @p deadline_ms is
 * replaced only when the link has a deadline of its own (the connect of one address, an RS-485
 * turnaround). @p sending tells which direction a connected link waits for.
 */
void		client_link_wait(const client_link_t* link, bool sending, os_wait_entry_t* entry, u64* deadline_ms);

#endif
