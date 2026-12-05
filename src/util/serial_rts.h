/**
 * @file
 * @brief Manual RTS turnaround of an RS-485 line (RS485_RTS): the state machine the serial
 *        transports and the client share.
 */
#ifndef SERIAL_RTS_H
#define SERIAL_RTS_H

#include "os/os_serial.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum rts_phase_t rts_phase_t;
typedef struct serial_rts_t serial_rts_t;

/** @brief Waits at most this long are spun with os_sleep_us(); longer ones go through the caller's poll deadline. */
enum
{
	SERIAL_RTS_SPIN_US = 2000,
};

/** @brief Where one transmission is: the caller writes only in RTS_SEND. */
enum rts_phase_t
{
	RTS_IDLE,	/**< receiving; nothing in progress */
	RTS_LEAD,	/**< RTS asserted, waiting delay_before_us */
	RTS_SEND,	/**< the frame may be written */
	RTS_AIR,	/**< written; waiting until the last bit has left the UART */
	RTS_TAIL,	/**< waiting delay_after_us before releasing RTS */
};

/**
 * @brief The turnaround of one serial line, caller-owned.
 *
 * Per frame: serial_rts_begin(), serial_rts_advance() until RTS_SEND, write the frame,
 * serial_rts_sent(), serial_rts_advance() until RTS_IDLE. Nothing here blocks for more than
 * SERIAL_RTS_SPIN_US, except os_serial_drain() on a line that cannot count its queue; between
 * calls the owner waits serial_rts_poll_ms().
 */
struct serial_rts_t
{
	os_serial_t	fd;
	os_rs485_t	rs;
	u32		char_us;	/**< one character on the line; 0 = baud unknown */
	rts_phase_t	phase;
	u64		deadline_us;	/**< end of the timed phase */
	u64		start_us;	/**< when RTS_SEND began */
};

/** @brief Characters per second of the line format: start bit, data bits, parity bit, stop bits. */
static inline u32
serial_char_bits(u32 data_bits, parity_t parity, u32 stop_bits)
{
	return 1 + data_bits + (parity != PARITY_NONE ? 1 : 0) + stop_bits;
}

/** @brief True when the line is under manual RTS control. */
static inline bool
serial_rts_on(const serial_rts_t* rts)
{
	return rts->rs.mode == RS485_RTS;
}

/**
 * @brief Puts a line that opens under RS485_RTS in the receive state: the driver's RS-485 mode is
 *        switched off (best effort), then RTS (or the callback) is set to receive.
 *
 * Returns false when the RTS line refuses (a PTY has none).
 */
bool	serial_rts_open(os_serial_t fd, const os_rs485_t* rs);

/**
 * @brief Prepares `rts` for `fd` (the line is already in the receive state); a char_bits of 0
 *        or a baud of 0 leaves the air time unknown (only the queue is awaited).
 */
void	serial_rts_init(serial_rts_t* rts, os_serial_t fd, const os_rs485_t* rs, u32 baud, u32 char_bits);

/** @brief Starts a transmission (RTS_IDLE to RTS_LEAD): asserts RTS. */
void	serial_rts_begin(serial_rts_t* rts);

/** @brief Records that all `bytes` of the frame were written (RTS_SEND to RTS_AIR). */
void	serial_rts_sent(serial_rts_t* rts, u32 bytes);

/**
 * @brief Moves through every phase that is due, spinning over waits of SERIAL_RTS_SPIN_US or less;
 *        returns the phase it stopped in (RTS_SEND, RTS_IDLE, or a timed one still waiting).
 */
rts_phase_t	serial_rts_advance(serial_rts_t* rts);

/**
 * @brief How long the owner may wait before calling serial_rts_advance() again, in poll
 *        milliseconds: -1 when nothing timed is pending (RTS_IDLE, RTS_SEND), 0 to act now.
 */
int	serial_rts_poll_ms(const serial_rts_t* rts);

/** @brief Releases RTS at once when a transmission is in progress (the line is closing). */
void	serial_rts_abort(serial_rts_t* rts);

#endif
