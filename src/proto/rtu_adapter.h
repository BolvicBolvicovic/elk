/**
 * @file
 * @brief The Modbus RTU framing on a byte stream, whatever the link: the adapter of a serial line or of TCP connections.
 *
 * It knows no link: it speaks net_proto_t (net/net_proto.h) and the medium that drives it (a TCP
 * stream or a serial line, chosen by rtu_server.c) owns the sockets, the wait and the sending of
 * replies. The link only changes a few details, taken from `options.link`: a serial line is one
 * permanent connection with optional character timing and no disconnect fault; TCP has many
 * connections, each dropped by a disconnect fault, and times frames by reads only.
 */
#ifndef RTU_ADAPTER_H
#define RTU_ADAPTER_H

#include "net/net_proto.h"
#include "proto/proto_common.h"
#include "proto/rtu_framer.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct rtu_adapter_t rtu_adapter_t;

/** @brief Limits of the RTU adapter. */
enum
{
	RTU_MAX_CONNECTIONS = 32,	/**< TCP connections; a serial line uses the first state only */
};

/**
 * @brief All state of an RTU adapter: the options, the framer context and the state of every
 *        connection. The caller keeps it at a stable address while a medium drives it.
 */
struct rtu_adapter_t
{
	proto_server_options_t	options;
	rtu_framer_ctx_t	ctx;
	rng_t			rng;
	u32			gap_ms;		/**< effective t3.5 in ms (rtu_effective_gap_ms()) */
	rtu_framer_t		conns[RTU_MAX_CONNECTIONS];	/**< the state of each connection, handed to the medium */
};

/** @brief Resets *adapter for @p options (its `link` says which). */
void	rtu_adapter_init(rtu_adapter_t* adapter, const proto_server_options_t* options);

/** @brief The operations the medium calls; @p adapter is the `actx` it passes back. */
const net_proto_t*	rtu_adapter_proto(const rtu_adapter_t* adapter);

#endif
