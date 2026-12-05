/**
 * @file
 * @brief Serial devices, PTYs and byte-stream handles: open and configure, raw read/write.
 *
 * A byte-stream handle is also what the `*_fd` server modes hand in, so reads and writes here
 * work on any such handle. Reads and writes are nonblocking; failures leave the error for the
 * os_error.h classifiers.
 */
#ifndef OS_SERIAL_H
#define OS_SERIAL_H

#include "vlib/c_types.h"
#include <stdbool.h>
#include <stddef.h>

/**
 * @brief Serial device, PTY or byte-stream handle.
 *
 * A file descriptor on POSIX. On Windows a small positive number naming one of the open COM
 * ports of os_serial_win32.c; it goes into an os_wait_entry_t as is (os_wait() tells it from a
 * SOCKET by its range).
 */
typedef int os_serial_t;
typedef enum parity_t parity_t;
typedef enum rs485_t rs485_t;
typedef struct os_rs485_t os_rs485_t;

/** @brief Invalid serial handle. */
enum
{
	OS_SERIAL_INVALID = -1,
};

/** @brief Serial parity for byte streams; mark/space need CMSPAR on the host. */
enum parity_t
{
	PARITY_NONE,
	PARITY_EVEN,
	PARITY_ODD,
	PARITY_MARK,
	PARITY_SPACE,
};

/** @brief How a serial line is switched between receiving and transmitting (RS-485). */
enum rs485_t
{
	RS485_OFF,		/**< nothing: the adapter or the wiring handles the direction */
	RS485_KERNEL,		/**< the serial driver toggles RTS around each transmission */
	RS485_RTS,		/**< mogbus toggles RTS itself around each transmission (util/serial_rts.h) */
};

/** @brief User RTS callback: `transmit` is the logical state (true = the line sends), polarity is the callback's business. */
typedef void (*os_rts_fn)(void* user, bool transmit);

/** @brief RS-485 settings of a serial line; the one struct every layer passes along. */
struct os_rs485_t
{
	rs485_t	mode;			/**< RS485_OFF disables the driver mode */
	bool	rts_active_low;		/**< false: RTS asserted while sending; true: asserted while receiving */
	u32	delay_before_us;	/**< 0 to 100000, RTS to first bit; RS485_KERNEL: the drivers take whole milliseconds, so it is rounded up; RS485_RTS: exact */
	u32	delay_after_us;		/**< 0 to 100000, last bit to RTS release; like the delay before */
	os_rts_fn set_rts;		/**< RS485_RTS only: replaces the RTS ioctl; rts_active_low is not applied to its argument */
	void*	set_rts_user;		/**< first argument of set_rts */
};

/** @brief True when the mode is known, both delays are within 0 to 100000 us and set_rts only goes with RS485_RTS. */
static inline bool
os_rs485_valid(const os_rs485_t* rs)
{
	return (unsigned)rs->mode <= RS485_RTS &&
	       rs->delay_before_us <= 100000 &&
	       rs->delay_after_us <= 100000 &&
	       (!rs->set_rts || rs->mode == RS485_RTS);
}

/** @brief False where serial devices are not implemented (the wasm build). */
bool		os_serial_supported(void);

/**
 * @brief False where a caller's byte-stream handle cannot serve the `*_fd` modes (Windows,
 *        wasm).
 */
bool		os_serial_fd_supported(void);

/** @brief True for a standard termios baud rate (9600, 19200, 115200, ...). */
bool		os_baud_is_standard(u32 baud);

/**
 * @brief Line-format c_cflag bits to clear and set for the requested serial mode. data_bits is
 *        7 or 8.
 *
 * Returns false when mark/space parity is requested without CMSPAR support.
 */
bool		os_serial_line_flags(u32 data_bits, parity_t parity, u32 stop_bits,
				     u32* clear, u32* set);

/** @brief Configured baud of a real tty, or 0 for PTYs and non-tty handles. */
u32		os_serial_baud(os_serial_t fd);

/**
 * @brief Opens a serial device (pty = false, `path`) or creates a PTY (pty = true) in raw mode
 *        with the given line format; the handle is nonblocking.
 *
 * baud 0 keeps the device's speed. For a PTY, the slave handle is stored in `slave_fd` (keep it
 * open so the master never sees a hangup) and its name in `name`. Prints the reason to stderr
 * and returns OS_SERIAL_INVALID on failure. Windows has no PTYs; its device paths are `COM3` or
 * `\\.\COM12`.
 */
os_serial_t	os_serial_open(bool pty, const char* label, const char* path, u32 baud,
			       u32 data_bits, parity_t parity, u32 stop_bits,
			       os_serial_t* slave_fd, char* name, size_t name_size);

/**
 * @brief Asks the driver of a real serial port for low-latency mode (Linux `ASYNC_LOW_LATENCY`),
 *        so received characters are handed to user space as soon as possible.
 *
 * Returns false when the handle is not a serial port or the driver refuses (PTYs, sockets and
 * many USB adapters); the caller carries on with the driver's own latency.
 */
bool		os_serial_low_latency(os_serial_t fd);

/**
 * @brief Switches the driver's RS-485 mode (Linux `TIOCSRS485`; Windows `RTS_CONTROL_TOGGLE`).
 *
 * Returns false when the handle is not a serial port or the driver refuses; errno is left for
 * the os_error.h classifiers. On Linux a PTY fails with ENOTTY, as do many USB adapters
 * (a driver without RS-485 support). Windows toggle mode has no delays and no inverted
 * polarity, so nonzero delays or rts_active_low fail there; wasm always fails. Any mode but
 * RS485_KERNEL switches the driver mode off (RS485_RTS leaves RTS to the caller).
 */
bool		os_serial_rs485(os_serial_t fd, const os_rs485_t* rs);

/**
 * @brief Drives the RTS line by hand (asserted = logic "on"); polarity is the caller's business.
 *
 * Returns false when the handle has no modem lines: a PTY fails with ENOTTY on Linux.
 */
bool		os_serial_set_rts(os_serial_t fd, bool asserted);

/**
 * @brief Bytes written but not yet on the wire, or -1 when unsupported or failing.
 *
 * On Linux this is `TIOCOUTQ` and, when that is 0, 1 while the UART shift register is still
 * busy (`TIOCSERGETLSR`, where the driver has it). A PTY answers its queue length (0 when empty).
 * On Windows it is the driver's output queue (`cbOutQue`) only.
 */
s64		os_serial_tx_pending(os_serial_t fd);

/**
 * @brief Blocks until the output is transmitted (`tcdrain`, `FlushFileBuffers`).
 *
 * Returns false on error or where unsupported. Only for callers that may block.
 */
bool		os_serial_drain(os_serial_t fd);

/** @brief Reads up to len bytes: bytes read, 0 at end of stream, -1 on error (see os_retry()). */
s64		os_serial_read(os_serial_t fd, void* buf, u32 len);

/** @brief Writes up to len bytes: bytes written or -1. */
s64		os_serial_write(os_serial_t fd, const void* buf, u32 len);

/** @brief Closes a serial handle; the caller must not use it afterwards. */
void		os_serial_close(os_serial_t fd);

#endif
