/**
 * @file
 * @brief The one table of the transports (the valid link and framing pairs): their names and
 *        traits, and the mapping from and to elk_link_t and elk_framing_t, shared by servers,
 *        clients, remotes, the config parser and the public API.
 */
#include "util/transport.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

/** @brief The name of every transport, indexed by transport_t; XPORTS lists them. */
static const char* const TRANSPORT_NAMES[TRANSPORT_COUNT] = {
#define TRANSPORT_NAME(constant, text) [constant] = text,
	XPORTS(TRANSPORT_NAME)
#undef TRANSPORT_NAME
};

/** @brief The traits of every transport, indexed by transport_t. */
static const u32 TRANSPORT_TRAITS[TRANSPORT_COUNT] = {
	[XPORT_TCP]          = TRANSPORT_TCP | TRANSPORT_MBAP,
	[XPORT_RTU_PTY]      = TRANSPORT_PTY | TRANSPORT_RTU,
	[XPORT_RTU_DEVICE]   = TRANSPORT_SERIAL | TRANSPORT_RTU,
	[XPORT_RTU_TCP]      = TRANSPORT_TCP | TRANSPORT_RTU,
	[XPORT_ASCII_PTY]    = TRANSPORT_PTY | TRANSPORT_ASCII,
	[XPORT_ASCII_DEVICE] = TRANSPORT_SERIAL | TRANSPORT_ASCII,
	[XPORT_ASCII_TCP]    = TRANSPORT_TCP | TRANSPORT_ASCII,
	[XPORT_RTU_FD]       = TRANSPORT_FD | TRANSPORT_RTU,
	[XPORT_ASCII_FD]     = TRANSPORT_FD | TRANSPORT_ASCII,
	[XPORT_UDP]          = TRANSPORT_UDP | TRANSPORT_MBAP,
	[XPORT_ASCII_UDP]    = TRANSPORT_UDP | TRANSPORT_ASCII,
	[XPORT_RTU_UDP]      = TRANSPORT_UDP | TRANSPORT_RTU,
	[XPORT_MQTT]         = TRANSPORT_TCP | TRANSPORT_MQTT,
};

/** @brief The link and framing of every transport, indexed by transport_t. */
static const struct
{
	elk_link_t	link;
	elk_framing_t	framing;
} TRANSPORT_PAIRS[TRANSPORT_COUNT] = {
	[XPORT_TCP]          = { ELK_LINK_TCP,    ELK_FRAMING_MODBUS_MBAP },
	[XPORT_RTU_PTY]      = { ELK_LINK_PTY,    ELK_FRAMING_MODBUS_RTU },
	[XPORT_RTU_DEVICE]   = { ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_RTU },
	[XPORT_RTU_TCP]      = { ELK_LINK_TCP,    ELK_FRAMING_MODBUS_RTU },
	[XPORT_ASCII_PTY]    = { ELK_LINK_PTY,    ELK_FRAMING_MODBUS_ASCII },
	[XPORT_ASCII_DEVICE] = { ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_ASCII },
	[XPORT_ASCII_TCP]    = { ELK_LINK_TCP,    ELK_FRAMING_MODBUS_ASCII },
	[XPORT_RTU_FD]       = { ELK_LINK_FD,     ELK_FRAMING_MODBUS_RTU },
	[XPORT_ASCII_FD]     = { ELK_LINK_FD,     ELK_FRAMING_MODBUS_ASCII },
	[XPORT_UDP]          = { ELK_LINK_UDP,    ELK_FRAMING_MODBUS_MBAP },
	[XPORT_ASCII_UDP]    = { ELK_LINK_UDP,    ELK_FRAMING_MODBUS_ASCII },
	[XPORT_RTU_UDP]      = { ELK_LINK_UDP,    ELK_FRAMING_MODBUS_RTU },
	[XPORT_MQTT]         = { ELK_LINK_TCP,    ELK_FRAMING_MQTT },
};

/** @brief The name of every link, indexed by elk_link_t; ELK_LINKS lists them. */
static const char* const LINK_NAMES[] = {
#define LINK_NAME(constant, text) [constant] = text,
	ELK_LINKS(LINK_NAME)
#undef LINK_NAME
};

/** @brief The name of every framing, indexed by elk_framing_t; ELK_FRAMINGS lists them. */
static const char* const FRAMING_NAMES[] = {
#define FRAMING_NAME(constant, text) [constant] = text,
	ELK_FRAMINGS(FRAMING_NAME)
#undef FRAMING_NAME
};

const char*
elk_link_name(elk_link_t link)
{
	return (u32)link < ARRAY_COUNT(LINK_NAMES) ? LINK_NAMES[link] : "";
}

const char*
elk_framing_name(elk_framing_t framing)
{
	return (u32)framing < ARRAY_COUNT(FRAMING_NAMES) ? FRAMING_NAMES[framing] : "";
}

elk_link_t
transport_link(transport_t transport)
{
	return TRANSPORT_PAIRS[(u32)transport < TRANSPORT_COUNT ? transport : XPORT_TCP].link;
}

elk_framing_t
transport_framing(transport_t transport)
{
	return TRANSPORT_PAIRS[(u32)transport < TRANSPORT_COUNT ? transport : XPORT_TCP].framing;
}

transport_t
transport_of(elk_link_t link, elk_framing_t framing)
{
	transport_t transport = XPORT_TCP;

	(void)transport_from_pair(link, framing, &transport);
	return transport;
}

bool
transport_from_pair(elk_link_t link, elk_framing_t framing, transport_t* out)
{
	for (u32 i = 0; i < TRANSPORT_COUNT; i++)
	{
		if (TRANSPORT_PAIRS[i].link != link ||
		    TRANSPORT_PAIRS[i].framing != framing)
			continue;
		*out = (transport_t)i;
		return true;
	}
	return false;
}

const char*
transport_name(transport_t transport)
{
	return (u32)transport < TRANSPORT_COUNT ? TRANSPORT_NAMES[transport] : "";
}

bool
transport_is(transport_t transport, u32 traits)
{
	return (u32)transport < TRANSPORT_COUNT && (TRANSPORT_TRAITS[transport] & traits) != 0;
}

bool
transport_unit_ok(transport_t transport, u8 unit)
{
	return transport_is(transport, TRANSPORT_MBAP) ||
	       (unit >= 1 && unit <= 247);
}

bool
transport_from_name(const char* name, u32 traits, transport_t* out)
{
	for (u32 i = 0; i < TRANSPORT_COUNT; i++)
	{
		if ((TRANSPORT_TRAITS[i] & traits) == 0 ||
		    strcmp(name, TRANSPORT_NAMES[i]) != 0)
			continue;
		*out = (transport_t)i;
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
		if (TRANSPORT_TRAITS[i] & traits)
			used += (u32)snprintf(out + used, size - used, "%s%s", used ? ", " : "", TRANSPORT_NAMES[i]);
	}
}
