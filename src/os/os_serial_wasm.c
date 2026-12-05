/**
 * @file
 * @brief WebAssembly serial stub: the playground has no serial ports, PTYs or byte-stream handles.
 *
 * The baud table is the POSIX one so a config validates the same on every platform.
 */
#include "os/os_serial.h"
#include <stdio.h>

static const u32 g_baud_table[] = {
	50, 75, 110, 134, 150, 200, 300, 600, 1200, 1800, 2400, 4800, 9600, 19200, 38400, 57600,
	115200, 230400, 460800, 500000, 576000, 921600, 1000000, 1152000, 1500000, 2000000,
	2500000, 3000000, 3500000, 4000000,
};

bool
os_serial_supported(void)
{
	return false;
}

bool
os_serial_fd_supported(void)
{
	return false;
}

bool
os_baud_is_standard(u32 baud)
{
	for (u32 i = 0; i < (u32)(sizeof(g_baud_table) / sizeof(g_baud_table[0])); i++)
	{
		if (g_baud_table[i] == baud)
			return true;
	}
	return false;
}

u32
os_serial_baud(os_serial_t fd)
{
	(void)fd;
	return 0;
}

os_serial_t
os_serial_open(bool pty, const char* label, const char* path, u32 baud,
	       u32 data_bits, parity_t parity, u32 stop_bits,
	       os_serial_t* slave_fd, char* name, size_t name_size)
{
	(void)path;
	(void)baud;
	(void)data_bits;
	(void)parity;
	(void)stop_bits;
	(void)slave_fd;
	(void)name;
	(void)name_size;
	if (pty)
		fprintf(stderr, "%s PTY mode is not supported on this platform\n", label);
	else
		fprintf(stderr, "%s serial ports are not supported on this platform\n", label);
	return OS_SERIAL_INVALID;
}

bool
os_serial_low_latency(os_serial_t fd)
{
	(void)fd;
	return false;
}

bool
os_serial_rs485(os_serial_t fd, const os_rs485_t* rs)
{
	(void)fd;
	(void)rs;
	return false;
}

bool
os_serial_set_rts(os_serial_t fd, bool asserted)
{
	(void)fd;
	(void)asserted;
	return false;
}

s64
os_serial_tx_pending(os_serial_t fd)
{
	(void)fd;
	return -1;
}

bool
os_serial_drain(os_serial_t fd)
{
	(void)fd;
	return false;
}

s64
os_serial_read(os_serial_t fd, void* buf, u32 len)
{
	(void)fd;
	(void)buf;
	(void)len;
	return -1;
}

s64
os_serial_write(os_serial_t fd, const void* buf, u32 len)
{
	(void)fd;
	(void)buf;
	(void)len;
	return -1;
}

void
os_serial_close(os_serial_t fd)
{
	(void)fd;
}
