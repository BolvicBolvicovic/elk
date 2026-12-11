/**
 * @file
 * @brief The one table of the transports: their names (as the config spells them) and traits,
 *        shared by servers, clients, remotes, the config parser and the public API.
 */
#include "util/transport.h"
#include <stdio.h>
#include <string.h>

/** @brief Name and traits of every transport, indexed by elk_transport_t. */
static const struct
{
	const char*	name;
	u32		traits;
} TRANSPORTS[TRANSPORT_COUNT] = {
	[ELK_TRANSPORT_TCP]          = { "tcp",          TRANSPORT_TCP | TRANSPORT_MBAP },
	[ELK_TRANSPORT_RTU_PTY]      = { "rtu-pty",      TRANSPORT_PTY | TRANSPORT_RTU },
	[ELK_TRANSPORT_RTU_DEVICE]   = { "rtu-device",   TRANSPORT_SERIAL | TRANSPORT_RTU },
	[ELK_TRANSPORT_RTU_TCP]      = { "rtu-tcp",      TRANSPORT_TCP | TRANSPORT_RTU },
	[ELK_TRANSPORT_ASCII_PTY]    = { "ascii-pty",    TRANSPORT_PTY | TRANSPORT_ASCII },
	[ELK_TRANSPORT_ASCII_DEVICE] = { "ascii-device", TRANSPORT_SERIAL | TRANSPORT_ASCII },
	[ELK_TRANSPORT_ASCII_TCP]    = { "ascii-tcp",    TRANSPORT_TCP | TRANSPORT_ASCII },
	[ELK_TRANSPORT_RTU_FD]       = { "rtu-fd",       TRANSPORT_FD | TRANSPORT_RTU },
	[ELK_TRANSPORT_ASCII_FD]     = { "ascii-fd",     TRANSPORT_FD | TRANSPORT_ASCII },
	[ELK_TRANSPORT_UDP]          = { "udp",          TRANSPORT_UDP | TRANSPORT_MBAP },
	[ELK_TRANSPORT_ASCII_UDP]    = { "ascii-udp",    TRANSPORT_UDP | TRANSPORT_ASCII },
	[ELK_TRANSPORT_RTU_UDP]      = { "rtu-udp",      TRANSPORT_UDP | TRANSPORT_RTU },
	[ELK_TRANSPORT_MQTT]         = { "mqtt",         TRANSPORT_TCP | TRANSPORT_MQTT },
};

const char*
elk_transport_name(elk_transport_t transport)
{
	return (u32)transport < TRANSPORT_COUNT ? TRANSPORTS[transport].name : "";
}

bool
transport_is(elk_transport_t transport, u32 traits)
{
	return (u32)transport < TRANSPORT_COUNT && (TRANSPORTS[transport].traits & traits) != 0;
}

bool
transport_unit_ok(elk_transport_t transport, u8 unit)
{
	return transport_is(transport, TRANSPORT_MBAP) ||
	       (unit >= 1 && unit <= 247);
}

bool
transport_from_name(const char* name, u32 traits, elk_transport_t* out)
{
	for (u32 i = 0; i < TRANSPORT_COUNT; i++)
	{
		if ((TRANSPORTS[i].traits & traits) == 0 ||
		    strcmp(name, TRANSPORTS[i].name) != 0)
			continue;
		*out = (elk_transport_t)i;
		return true;
	}
	return false;
}

void
transport_list(u32 traits, char* out, u32 size)
{
	u32 used = 0;

	out[0] = '\0';
	for (u32 i = 0; i < TRANSPORT_COUNT && used + 1 < size; i++)
	{
		if (TRANSPORTS[i].traits & traits)
			used += (u32)snprintf(out + used, size - used, "%s%s", used ? ", " : "", TRANSPORTS[i].name);
	}
}
