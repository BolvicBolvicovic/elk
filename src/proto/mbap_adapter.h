/**
 * @file
 * @brief The Modbus TCP (MBAP) framing on a byte stream: the adapter of the TCP stream medium.
 *
 * It knows no link: it speaks net_proto_t (net/net_proto.h) and the medium that drives it (the
 * TCP stream, joined by tcp_server.c, which also owns TLS) owns the sockets, the wait and the
 * sending of replies.
 */
#ifndef MBAP_ADAPTER_H
#define MBAP_ADAPTER_H

#include "modbus/mbap.h"
#include "net/net_proto.h"
#include "proto/proto_common.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct mbap_conn_t mbap_conn_t;
typedef struct mbap_adapter_t mbap_adapter_t;

/** @brief Limits of the MBAP adapter. */
enum
{
	MBAP_MAX_CONNECTIONS = 32,
};

/**
 * @brief The MBAP adapter state of one client connection.
 *
 * A connection handles one request at a time: while a response is waiting to be sent (tx_len >
 * 0) or a gateway device's request is upstream (`forward` not idle) no new request is read.
 */
struct mbap_conn_t
{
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

/** @brief All state of an MBAP adapter: the options and the state of every connection. */
struct mbap_adapter_t
{
	proto_server_options_t	options;
	rng_t			rng;
	mbap_conn_t		conns[MBAP_MAX_CONNECTIONS];	/**< the state of each connection, handed to the medium */
};

/** @brief Resets *adapter for @p options. */
void	mbap_adapter_init(mbap_adapter_t* adapter, const proto_server_options_t* options);

/** @brief The operations the medium calls; the adapter is the `actx` it passes back. */
const net_proto_t*	mbap_adapter_proto(void);

#endif
