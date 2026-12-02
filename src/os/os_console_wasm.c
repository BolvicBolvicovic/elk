/**
 * @file
 * @brief WebAssembly console: no process signals and no terminal.
 */
#include "os/os_console.h"

void
os_console_on_stop(void (*handler)(void))
{
	(void)handler;
}

bool
os_console_terminal(u32* rows, u32* cols)
{
	if (rows)
		*rows = 0;
	if (cols)
		*cols = 0;
	return false;
}
