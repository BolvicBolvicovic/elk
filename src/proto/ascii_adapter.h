/**
 * @file
 * @brief The Modbus ASCII framing on a byte stream, whatever the link: the adapter of a serial line or of TCP connections.
 *
 * It knows no link: it speaks net_proto_t (net/net_proto.h) and the medium that drives it (a TCP
 * stream or a serial line, chosen by ascii_server.c) owns the sockets, the wait and the sending of
 * replies. Framing is CR LF, not silence timing, so a partial frame is expired only after one
 * second without a new byte. The link only changes one detail, taken from `options.link`: on TCP
 * a disconnect fault asks the medium to drop the connection; a serial line has none to drop.
 */
#ifndef ASCII_ADAPTER_H
#define ASCII_ADAPTER_H

#include "net/net_proto.h"
#include "proto/proto_common.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct ascii_adapter_t ascii_adapter_t;
typedef struct ascii_conn_t ascii_conn_t;

/** @brief Limits of the ASCII adapter. */
enum
{
	ASCII_MAX_CONNECTIONS      = 32,	/**< TCP connections; a serial line uses the first state only */
	ASCII_INTERCHAR_TIMEOUT_MS = 1000,	/**< time without a byte after which a partial frame is dropped */
};

/** @brief The ASCII adapter state of one connection: receive buffer, reply, gateway forward. */
struct ascii_conn_t
{
	u8			rx[MODBUS_ASCII_MAX_FRAME];
	u32			rx_len;
	u64			last_rx_ms;
	pending_response_t	pending;
	net_forward_t		forward;	/**< the request a gateway device sent to its remote, if any; frames received meanwhile are ignored */
	bool			fault_disconnect; /**< a disconnect fault asks the medium to close (TCP only) */
};

/**
 * @brief All state of an ASCII adapter: the options and the state of every connection. The caller
 *        keeps it at a stable address while a medium drives it.
 */
struct ascii_adapter_t
{
	proto_server_options_t	options;
	rng_t			rng;
	ascii_conn_t		conns[ASCII_MAX_CONNECTIONS];	/**< the state of each connection, handed to the medium */
};

/** @brief Resets *adapter for @p options (its `link` says which). */
void	ascii_adapter_init(ascii_adapter_t* adapter, const proto_server_options_t* options);

/** @brief The operations the medium calls; @p adapter is the `actx` it passes back. */
const net_proto_t*	ascii_adapter_proto(const ascii_adapter_t* adapter);

#endif
