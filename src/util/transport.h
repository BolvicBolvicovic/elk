/**
 * @file
 * @brief The transports of endpoints, clients and remotes: one enum (elk_transport_t of
 *        include/elk.h), one table of names and traits (transport.c).
 */
#ifndef TRANSPORT_H
#define TRANSPORT_H

#include "elk.h"
#include "vlib/bits.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/** @brief Number of transports, the size of tables indexed by elk_transport_t (a public enum without a count member). */
enum { TRANSPORT_COUNT = ELK_TRANSPORT_MQTT + 1 };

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

/** @brief The name of a transport as the config spells it, e.g. "rtu-tcp"; "" for a value out of range. */
const char*	transport_name(elk_transport_t transport);

/** @brief True when `transport` is a valid transport with any of the `traits`. */
bool	transport_is(elk_transport_t transport, u32 traits);

/**
 * @brief True when a device with unit id `unit` can be served over `transport`: MBAP framing
 *        carries any unit id, RTU and ASCII only 1-247 (0 is broadcast, 248-255 are reserved).
 */
bool	transport_unit_ok(elk_transport_t transport, u8 unit);

/** @brief The transport called `name` among those with any of the `traits`; false when there is none. */
bool	transport_from_name(const char* name, u32 traits, elk_transport_t* out);

/**
 * @brief Writes the names of the transports with any of the `traits`, comma-separated, for messages.
 *
 * The output is always NUL-terminated within `size`.
 */
void	transport_list(u32 traits, char* out, u32 size);

#endif
