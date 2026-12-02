/**
 * @file
 * @brief WebAssembly serial edge: serial devices and PTYs do not exist in the page.
 *
 * The *FD server modes are the only byte-stream path a page could use, and they receive their
 * handle from the host, so every opener here fails cleanly and the transports never select a
 * serial mode in the sandbox.
 */
#include "os/os_serial.h"
#include <errno.h>

bool
os_serial_supported(void)
{
	return false;
}

bool
os_baud_is_standard(u32 baud)
{
	switch (baud)
	{
		case 1200:
		case 2400:
		case 4800:
		case 9600:
		case 19200:
		case 38400:
		case 57600:
		case 115200:
		case 230400:
		case 460800:
		case 921600: return true;
		default: return false;
	}
}

bool
os_serial_line_flags(u32 data_bits, parity_t parity, u32 stop_bits, u32* clear, u32* set)
{
	(void)data_bits;
	(void)parity;
	(void)stop_bits;
	(void)clear;
	(void)set;
	errno = ENOSYS;
	return false;
}

u32
os_serial_baud(os_serial_t fd)
{
	(void)fd;
	return 0;
}

os_serial_t
os_serial_open(bool pty, const char* label, const char* path, u32 baud, u32 data_bits,
	       parity_t parity, u32 stop_bits, os_serial_t* slave_fd, char* name, size_t name_size)
{
	(void)pty;
	(void)label;
	(void)path;
	(void)baud;
	(void)data_bits;
	(void)parity;
	(void)stop_bits;
	(void)slave_fd;
	(void)name;
	(void)name_size;
	errno = ENOSYS;
	return OS_SERIAL_INVALID;
}

bool
os_serial_low_latency(os_serial_t fd)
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
	errno = EBADF;
	return -1;
}

s64
os_serial_write(os_serial_t fd, const void* buf, u32 len)
{
	(void)fd;
	(void)buf;
	(void)len;
	errno = EBADF;
	return -1;
}

void
os_serial_close(os_serial_t fd)
{
	(void)fd;
}
