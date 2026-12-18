/**
 * @file
 * @brief The valid (link, framing) pairs of endpoints, clients and remotes: one internal enum
 *        (transport_t), one table of names and traits (transport.c), and the mapping from and to
 *        the public elk_link_t and elk_framing_t.
 *
 * A transport is a link with a framing on it (TCP with RTU frames is "rtu-tcp"). The public API
 * and the config name the two halves; this table is the list of pairs that exist, so the code
 * that opens one switches on it.
 */
#ifndef TRANSPORT_H
#define TRANSPORT_H

#include "elk.h"
#include "vlib/bits.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/**
 * @brief The transports in value order, as `X(constant, "name")`; the name labels logs and metrics.
 */
#define XPORTS(X) \
	X(XPORT_TCP, "tcp")	/* Modbus TCP (MBAP), optionally TLS */ \
	X(XPORT_RTU_PTY, "rtu-pty")	/* RTU on a new PTY; see elk_endpoint_pty_name() */ \
	X(XPORT_RTU_DEVICE, "rtu-device")	/* RTU on the serial device `path` */ \
	X(XPORT_RTU_TCP, "rtu-tcp")	/* RTU frames over TCP */ \
	X(XPORT_ASCII_PTY, "ascii-pty")	/* ASCII on a new PTY; see elk_endpoint_pty_name() */ \
	X(XPORT_ASCII_DEVICE, "ascii-device")	/* ASCII on the serial device `path` */ \
	X(XPORT_ASCII_TCP, "ascii-tcp")	/* ASCII frames over TCP */ \
	X(XPORT_RTU_FD, "rtu-fd")	/* RTU on an open byte-stream fd you own */ \
	X(XPORT_ASCII_FD, "ascii-fd")	/* ASCII on an open byte-stream fd you own */ \
	X(XPORT_UDP, "udp")	/* Modbus UDP: one MBAP ADU per datagram */ \
	X(XPORT_ASCII_UDP, "ascii-udp")	/* Modbus ASCII: one CRLF-terminated frame per datagram */ \
	X(XPORT_RTU_UDP, "rtu-udp")	/* RTU frames, one per UDP datagram */ \
	X(XPORT_MQTT, "mqtt")	/* MQTT 3.1.1 to a broker: a remote transport (a `(remote ... (transport mqtt))` or elk_add_remote() publishes to it) and a client transport (elk_client_open(), see elk_client_read()); never an endpoint transport */

typedef enum transport_t transport_t;

/** @brief A valid (link, framing) pair: the transports that exist. */
enum transport_t
{
#define XPORT_ENUMERATOR(name, text) name,
	XPORTS(XPORT_ENUMERATOR)
#undef XPORT_ENUMERATOR
	TRANSPORT_COUNT,	/**< number of transports, the size of tables indexed by transport_t */
};

/** @brief What a transport is made of; transport_is() tests them. */
enum
{
	TRANSPORT_TCP    = BIT0,	/**< a TCP carrier */
	TRANSPORT_UDP    = BIT1,	/**< a UDP carrier, one frame per datagram */
	TRANSPORT_SERIAL = BIT2,	/**< a serial line at `path` (the *_DEVICE transports) */
	TRANSPORT_PTY    = BIT3,	/**< a new PTY */
	TRANSPORT_FD     = BIT4,	/**< a byte-stream fd of the host (host-only, never in a config) */
	TRANSPORT_MBAP   = BIT5,	/**< MBAP framing */
	TRANSPORT_RTU    = BIT6,	/**< RTU framing */
	TRANSPORT_ASCII  = BIT7,	/**< ASCII framing */
	TRANSPORT_MQTT   = BIT8,	/**< an MQTT 3.1.1 publisher to a broker (remote transports only) */

	TRANSPORT_NETWORK = TRANSPORT_TCP | TRANSPORT_UDP,
	TRANSPORT_STREAM  = TRANSPORT_SERIAL | TRANSPORT_PTY | TRANSPORT_FD,	/**< the byte-stream (serial-like) carriers */
	TRANSPORT_CLIENT  = TRANSPORT_NETWORK | TRANSPORT_SERIAL,	/**< what a client or a remote can talk over */
	TRANSPORT_CONFIG  = TRANSPORT_NETWORK | TRANSPORT_SERIAL | TRANSPORT_PTY,	/**< what (endpoint (transport ...)) accepts */
};

/** @brief The link of @p transport. */
elk_link_t	transport_link(transport_t transport);

/** @brief The framing of @p transport. */
elk_framing_t	transport_framing(transport_t transport);

/** @brief The transport of a link and framing; false when the pair does not exist (an MBAP serial line, an MQTT UDP link, ...). */
bool	transport_from_pair(elk_link_t link, elk_framing_t framing, transport_t* out);

/** @brief The transport of a link and framing that are known to be a pair (an endpoint that was accepted); TCP otherwise. */
transport_t	transport_of(elk_link_t link, elk_framing_t framing);

/** @brief The name of a transport, e.g. "rtu-tcp" (internal: logs and tests; the public names are the link and framing ones), e.g. "rtu-tcp"; "" for a value out of range. */
const char*	transport_name(transport_t transport);

/** @brief True when `transport` is a valid transport with any of the `traits`. */
bool	transport_is(transport_t transport, u32 traits);

/**
 * @brief True when a device with unit id `unit` can be served over `transport`: MBAP framing
 *        carries any unit id, RTU and ASCII only 1-247 (0 is broadcast, 248-255 are reserved).
 */
bool	transport_unit_ok(transport_t transport, u8 unit);

/** @brief The transport called `name` among those with any of the `traits`; false when there is none. */
bool	transport_from_name(const char* name, u32 traits, transport_t* out);

/**
 * @brief Writes the names of the transports with any of the `traits`, comma-separated, for messages.
 *
 * The output is always NUL-terminated within `size`.
 */
void	transport_list(u32 traits, char* out, u32 size);

#endif
