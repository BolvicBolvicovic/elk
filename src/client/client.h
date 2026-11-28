/**
 * @file
 * @brief Modbus client transport: one request/reply exchange over TCP, UDP or a serial line.
 *
 * A client talks to an endpoint over the wire only; it shares nothing with the servers. It owns
 * its memory (a private arena), connects lazily, reconnects on the next call after a connection
 * error, and blocks with a deadline, or runs stepwise without blocking (client_begin() and
 * client_step()). One thread at a time per client.
 */
#ifndef CLIENT_H
#define CLIENT_H

#include "os/os_serial.h"
#include "os/os_wait.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum client_mode_t client_mode_t;
typedef enum client_status_t client_status_t;
typedef struct client_options_t client_options_t;
typedef struct client_t client_t;

/** @brief Framing and carrier of a client. */
enum client_mode_t
{
	CLIENT_TCP,
	CLIENT_UDP,
	CLIENT_RTU_TCP,
	CLIENT_RTU_UDP,
	CLIENT_ASCII_TCP,
	CLIENT_ASCII_UDP,
	CLIENT_RTU_SERIAL,
	CLIENT_ASCII_SERIAL,
};

/** @brief Outcome of a client call. */
enum client_status_t
{
	CLIENT_OK,
	CLIENT_INVALID,		/**< bad argument or options */
	CLIENT_NOMEM,
	CLIENT_UNSUPPORTED,	/**< TLS in a build without it, or serial lines on a platform without them */
	CLIENT_IO,		/**< connect, send or receive failed, or the peer closed */
	CLIENT_TIMEOUT,		/**< no complete reply before the deadline (after the retries) */
	CLIENT_EXCEPTION,	/**< the server answered with a Modbus exception; see client_exception() */
	CLIENT_FRAME,		/**< malformed reply, or a reply that does not answer the request */
	CLIENT_PENDING,		/**< client_step(): the request is not finished, wait and step again */
};

/** @brief Client settings; strings are copied by client_new(). */
struct client_options_t
{
	client_mode_t	mode;
	const char*	host;		/**< IP literal or host name (resolved at connect time); NULL = 127.0.0.1 */
	u16		port;		/**< 0 is 802 with TLS and invalid otherwise */
	const char*	path;		/**< serial modes */
	u32		baud;		/**< serial modes; 0 keeps the device's speed */
	u32		data_bits;	/**< serial modes: 7 or 8 */
	parity_t	parity;
	u32		stop_bits;	/**< serial modes: 1 or 2 */
	u32		timeout_ms;	/**< per attempt; 0 = 1000 */
	u32		retries;	/**< extra attempts after a timeout */
	u32		byte_timeout_ms; /**< stream carriers: longest gap between the bytes of a reply; 0 = off */
	bool		tls;		/**< TLS over TCP: CLIENT_TCP only, needs a build with TLS */
	const char*	tls_ca_file;	/**< PEM; NULL = the system trust store */
	const char*	tls_cert_file;	/**< PEM client certificate, or NULL */
	const char*	tls_key_file;	/**< PEM key; NULL = the key is in tls_cert_file */
	const char*	tls_server_name; /**< name to check and send as SNI; NULL = host */
	bool		tls_verify;	/**< check the server certificate */
};

/**
 * @brief Creates a client; nothing is connected yet.
 *
 * With no client to own the message, a failure leaves its text per thread
 * (client_detached_error()).
 * @param options Settings.
 * @param out Receives the client, NULL on failure.
 * @return CLIENT_OK, CLIENT_INVALID, CLIENT_NOMEM or CLIENT_UNSUPPORTED.
 */
client_status_t	client_new(const client_options_t* options, client_t** out);

/** @brief Closes the connection and releases the client's memory; NULL is ignored. */
void		client_free(client_t* c);

/** @brief Connects now (a no-op when connected); the text of a failure is client_error(). */
client_status_t	client_connect(client_t* c);

/**
 * @brief Sends the PDU `req` (function code first) to `unit` and waits for the reply PDU.
 *
 * Reconnects first when needed and repeats a timed-out attempt `retries` times. Unit 0 on the
 * serial/RTU/ASCII modes is a broadcast: the frame is sent, nothing is awaited, *reply_len is 0.
 * On CLIENT_EXCEPTION the reply is still copied and client_exception() holds the code.
 */
client_status_t	client_request(client_t* c, u8 unit, const u8* req, u32 req_len,
			       u8* reply, u32 reply_cap, u32* reply_len);

/**
 * @brief Starts a request without blocking; client_step() carries it out.
 *
 * Takes the same arguments (copied) and applies the same checks as client_request(); nothing is
 * connected or sent yet. One request at a time per client.
 * @return CLIENT_OK when started, CLIENT_INVALID for a bad request or one already in flight.
 */
client_status_t	client_begin(client_t* c, u8 unit, const u8* req, u32 req_len);

/**
 * @brief Advances the request of client_begin() by what the carrier allows now; never blocks.
 *
 * Connects (a host name is resolved on the spot, which can block: use an IP literal when it
 * must not), handshakes TLS, sends, reads and retries after a timeout, exactly as
 * client_request() does. Call it again when the descriptor of client_wait_entry() is ready or
 * its deadline has passed. On CLIENT_OK the reply PDU is in `reply`; the other results are
 * those of client_request(). CLIENT_PENDING is the only one that leaves the request running.
 */
client_status_t	client_step(client_t* c, u8* reply, u32 reply_cap, u32* reply_len);

/**
 * @brief What a pending request waits for: the descriptor and events, and the absolute time
 * (os_now_ms()) at which client_step() must be called anyway.
 *
 * Returns false when no request is in flight. The entry's fd is invalid when the request can
 * be stepped at once.
 */
bool		client_wait_entry(const client_t* c, os_wait_entry_t* entry, u64* deadline_ms);

/** @brief True while a request started by client_begin() has not finished. */
bool		client_busy(const client_t* c);

/** @brief Abandons the request in flight; a stream connection is closed so a late reply is not misread. */
void		client_cancel(client_t* c);

/** @brief Text of the last failed call on this client; "" before the first failure. */
const char*	client_error(const client_t* c);

/** @brief Exception code of the last CLIENT_EXCEPTION. */
u8		client_exception(const client_t* c);

/** @brief Sets the text of client_error() for a failure detected above the transport. */
void		client_set_error(client_t* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

/** @brief Text of the last client_new() or mogbus_probe() failure of the calling thread. */
const char*	client_detached_error(void);

/** @brief Sets the per-thread text read by client_detached_error(); "" clears it. */
void		client_detached_errorf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
