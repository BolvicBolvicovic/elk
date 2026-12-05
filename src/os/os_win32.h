/**
 * @file
 * @brief Windows-only state shared by the os_*_win32.c files.
 */
#ifndef OS_WIN32_H
#define OS_WIN32_H

#include "vlib/c_types.h"
#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Set by the console control handler (another thread) and consumed by os_wait(), which
 *        then fails with WSAEINTR like a POSIX wait interrupted by a signal.
 */
extern volatile long os_win32_interrupt;

/**
 * @brief Range of the os_serial_t numbers of COM ports. Far above any SOCKET value (kernel
 *        handles stay below 2^26), so os_wait() tells the two apart by value.
 */
enum
{
	OS_WIN32_SERIAL_BASE = 0x40000000,
	OS_WIN32_SERIAL_END  = 0x40010000,
};

/** @brief True when an os_wait_entry_t fd is in the COM port range (open or not). */
bool	os_win32_serial_entry(uintptr_t fd);

/**
 * @brief Readiness of a COM port for os_wait(): the OS_WAIT_* bits that hold now.
 *
 * When none holds, appends the event handles to wait on (at most two) to handles and advances
 * handle_count, and lowers wait_ms to the longest wait before the port must be polled again (a
 * port without comm events). A closed or unknown port reports OS_WAIT_INVAL.
 */
short	os_win32_serial_poll(uintptr_t fd, short events, void** handles, u32* handle_count,
			     int* wait_ms);

#endif
