/**
 * @file
 * @brief Generic byte-stream medium for one serial line, PTY or host fd, driving a net_proto_t adapter.
 *
 * The line is one permanent "connection": the medium owns its net_conn_t and the adapter's state
 * hangs off it, so the adapters of the TCP stream medium and of a serial line share one interface
 * (see net_proto.h). The medium knows no protocol and includes nothing from modbus/. It owns:
 *
 * - the borrowed fd and the wait (net_poll(), so remotes and shared waits keep working);
 * - reads into a stack buffer handed to the adapter's feed(); while the adapter is busy without a
 *   reply queued (a request is upstream) the bytes that arrive are read and dropped;
 * - end of input and hang-up: a hang-up drops the queued reply and the upstream request (the
 *   adapter's close()) and ends the line; after an end of input the line ends once the adapter
 *   is no longer busy;
 * - writing the queued reply when due; on a handle that is not a real serial port the adapter can
 *   ask for line-rate pacing (one character per character time, through the poll timeout);
 * - the RS-485 RTS turnaround (serial_rts_t): RTS up, delay, write, air time, delay, RTS down.
 *   Waits longer than SERIAL_RTS_SPIN_US become poll deadlines, shorter ones are spun. The
 *   adapter hears reply_sent() only when RTS is released, so it stays busy and reads no new
 *   request until then. The optional set_rts callback runs inside the step with the lock held;
 * - the restart fault (net_link.h): the fd is borrowed (a PTY, a host fd or a port the endpoint
 *   opened with its settings), so it is never closed and reopened. The line goes silent instead:
 *   the adapter's state is reset (close()), the queued reply is lost, and input is read and
 *   discarded until the link's down time has passed.
 */
#ifndef NET_SERIAL_STREAM_H
#define NET_SERIAL_STREAM_H

#include "net/net_proto.h"
#include "os/os_serial.h"
#include "util/serial_rts.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct net_serial_t net_serial_t;
typedef struct net_obs_t net_obs_t;

/** @brief Limits of the serial stream medium. */
enum
{
	NET_SERIAL_RECV_MAX = 1024,	/**< bytes read from the line at once */
};

/** @brief The medium: the line and the adapter it serves; the caller keeps it at a stable address. */
struct net_serial_t
{
	const net_proto_t*	proto;
	void*			actx;
	net_conn_t		head;		/**< the one connection of the line */
	net_conn_t*		conn;		/**< `&head` */
	os_serial_t		fd;		/**< borrowed, never closed here */
	net_obs_t*		obs;		/**< wait hook and lock of the context; NULL = none */
	serial_rts_t		rts;		/**< RS485_RTS turnaround of the reply in flight */
	u32			tx_held;	/**< bytes of the reply written but not yet reported through reply_sent() (RS485_RTS) */
	u32			pace_char_us;	/**< reply pacing: time of one character on the line; 0 = write at once */
	u64			tx_start_us;	/**< when the paced reply began; 0 = not started */
};

/**
 * @brief Prepares the medium for @p fd (borrowed, already in the receive state) and calls the
 *        adapter's open(); @p state is the adapter's state of the line (caller-owned).
 *
 * @p baud and @p char_bits only date the end of a reply under RS485_RTS (0 = unknown).
 * @p pace_char_us, when non-zero, releases the reply one character per that many microseconds
 * (a pty or socket stands in for a line that would take that long); 0 writes it at once.
 */
void	net_serial_init(net_serial_t* line, const net_proto_t* proto, void* actx, void* state,
			os_serial_t fd, const os_rs485_t* rs485, u32 baud, u32 char_bits, u32 pace_char_us,
			net_obs_t* obs);

/**
 * @brief One wait-and-serve iteration, at most `max_wait_ms` (-1 = until the next deadline,
 *        1 s at most; 0 = nonblocking).
 *
 * Returns STEP_CONTINUE, STEP_DONE when the line ended (hang-up, end of input with
 * nothing left to send, an error event or a failed write) or STEP_ERROR if the wait failed.
 */
s32	net_serial_step(net_serial_t* line, s32 max_wait_ms);

/** @brief Releases RTS and lets the adapter drop its state (close()); idempotent. */
void	net_serial_close(net_serial_t* line);

#endif
