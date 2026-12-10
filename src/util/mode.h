/**
 * @file
 * @brief The transport modes of servers, clients and remotes: one enum (elk_mode_t of
 *        include/elk.h), one table of names and traits (mode.c).
 */
#ifndef MODE_H
#define MODE_H

#include "elk.h"
#include "vlib/bits.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/** @brief Number of modes, the size of tables indexed by elk_mode_t (a public enum without a count member). */
enum { MODE_COUNT = ELK_MODE_MQTT + 1 };

/** @brief What a mode is made of; mode_is() tests them. */
enum
{
	MODE_TCP    = BIT0,	/**< a TCP carrier */
	MODE_UDP    = BIT1,	/**< a UDP carrier, one frame per datagram */
	MODE_SERIAL = BIT2,	/**< a serial line at `path` (the *_DEVICE modes) */
	MODE_PTY    = BIT3,	/**< a new PTY */
	MODE_FD     = BIT4,	/**< a byte-stream fd of the host (host-only, never in a config) */
	MODE_MBAP   = BIT5,	/**< MBAP framing */
	MODE_RTU    = BIT6,	/**< RTU framing */
	MODE_ASCII  = BIT7,	/**< ASCII framing */
	MODE_MQTT   = BIT8,	/**< an MQTT 3.1.1 publisher to a broker (remote modes only) */

	MODE_NETWORK = MODE_TCP | MODE_UDP,
	MODE_STREAM  = MODE_SERIAL | MODE_PTY | MODE_FD,	/**< the byte-stream (serial-like) carriers */
	MODE_CLIENT  = MODE_NETWORK | MODE_SERIAL,	/**< what a client or a remote can talk over */
	MODE_CONFIG  = MODE_NETWORK | MODE_SERIAL | MODE_PTY,	/**< what (endpoint (mode ...)) accepts */
};

/** @brief True when `mode` is a valid mode with any of the `traits`. */
bool	mode_is(elk_mode_t mode, u32 traits);

/** @brief The mode called `name` among those with any of the `traits`; false when there is none. */
bool	mode_from_name(const char* name, u32 traits, elk_mode_t* out);

/**
 * @brief Writes the names of the modes with any of the `traits`, comma-separated, for messages.
 *
 * The output is always NUL-terminated within `size`.
 */
void	mode_list(u32 traits, char* out, u32 size);

#endif
