/**
 * @file
 * @brief The one table of the transport modes: their names (as the config spells them) and
 *        traits, shared by servers, clients, remotes, the config parser and the public API.
 */
#include "util/mode.h"
#include <stdio.h>
#include <string.h>

/** @brief Name and traits of every mode, indexed by elk_mode_t. */
static const struct
{
	const char*	name;
	u32		traits;
} MODES[MODE_COUNT] = {
	[ELK_MODE_TCP]          = { "tcp",          MODE_TCP | MODE_MBAP },
	[ELK_MODE_RTU_PTY]      = { "rtu-pty",      MODE_PTY | MODE_RTU },
	[ELK_MODE_RTU_DEVICE]   = { "rtu-device",   MODE_SERIAL | MODE_RTU },
	[ELK_MODE_RTU_TCP]      = { "rtu-tcp",      MODE_TCP | MODE_RTU },
	[ELK_MODE_ASCII_PTY]    = { "ascii-pty",    MODE_PTY | MODE_ASCII },
	[ELK_MODE_ASCII_DEVICE] = { "ascii-device", MODE_SERIAL | MODE_ASCII },
	[ELK_MODE_ASCII_TCP]    = { "ascii-tcp",    MODE_TCP | MODE_ASCII },
	[ELK_MODE_RTU_FD]       = { "rtu-fd",       MODE_FD | MODE_RTU },
	[ELK_MODE_ASCII_FD]     = { "ascii-fd",     MODE_FD | MODE_ASCII },
	[ELK_MODE_UDP]          = { "udp",          MODE_UDP | MODE_MBAP },
	[ELK_MODE_ASCII_UDP]    = { "ascii-udp",    MODE_UDP | MODE_ASCII },
	[ELK_MODE_RTU_UDP]      = { "rtu-udp",      MODE_UDP | MODE_RTU },
	[ELK_MODE_MQTT]         = { "mqtt",         MODE_TCP | MODE_MQTT },
};

const char*
elk_mode_name(elk_mode_t mode)
{
	return (u32)mode < MODE_COUNT ? MODES[mode].name : "";
}

bool
mode_is(elk_mode_t mode, u32 traits)
{
	return (u32)mode < MODE_COUNT && (MODES[mode].traits & traits) != 0;
}

bool
mode_from_name(const char* name, u32 traits, elk_mode_t* out)
{
	for (u32 i = 0; i < MODE_COUNT; i++)
	{
		if ((MODES[i].traits & traits) == 0 ||
		    strcmp(name, MODES[i].name) != 0)
			continue;
		*out = (elk_mode_t)i;
		return true;
	}
	return false;
}

void
mode_list(u32 traits, char* out, u32 size)
{
	u32 used = 0;

	out[0] = '\0';
	for (u32 i = 0; i < MODE_COUNT && used + 1 < size; i++)
	{
		if (MODES[i].traits & traits)
			used += (u32)snprintf(out + used, size - used, "%s%s", used ? ", " : "", MODES[i].name);
	}
}
