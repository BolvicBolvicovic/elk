/**
 * @file
 * @brief Manual RTS turnaround of an RS-485 line.
 */
#include "util/serial_rts.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

/** @brief Pause before asking the queue again when it is not empty yet. */
enum
{
	SERIAL_RTS_RECHECK_US = 200,
};

static void
rts_drive(const serial_rts_t* rts, bool transmit)
{
	if (rts->rs.set_rts)
	{
		rts->rs.set_rts(rts->rs.set_rts_user, transmit);
		return;
	}
	if (!os_serial_set_rts(rts->fd, transmit != rts->rs.rts_active_low))
		LOG_WARN("RS-485: cannot drive the RTS line");
}

bool
serial_rts_open(os_serial_t fd, const os_rs485_t* rs)
{
	if (!rs->set_rts)
	{
		/* A driver left in RS-485 mode would toggle RTS against us; a driver without it says no. */
		(void)os_serial_rs485(fd, rs);
		return os_serial_set_rts(fd, rs->rts_active_low);
	}
	rs->set_rts(rs->set_rts_user, false);
	return true;
}

void
serial_rts_init(serial_rts_t* rts, os_serial_t fd, const os_rs485_t* rs, u32 baud, u32 char_bits)
{
	memset(rts, 0, sizeof(*rts));
	rts->fd      = fd;
	rts->rs      = *rs;
	rts->char_us = baud && char_bits ? (u32)(((u64)char_bits * 1000000 + baud - 1) / baud) : 0;
}

void
serial_rts_begin(serial_rts_t* rts)
{
	rts_drive(rts, true);
	rts->phase       = RTS_LEAD;
	rts->deadline_us = os_now_us() + rts->rs.delay_before_us;
}

void
serial_rts_sent(serial_rts_t* rts, u32 bytes)
{
	u64 now = os_now_us();

	/* Whatever the driver queued leaves at line rate from the first write on. */
	rts->deadline_us = MAX(now, rts->start_us + (u64)bytes * rts->char_us);
	rts->phase       = RTS_AIR;
}

rts_phase_t
serial_rts_advance(serial_rts_t* rts)
{
	for (;;)
	{
		u64 now = os_now_us();

		switch (rts->phase)
		{
		case RTS_IDLE:
		case RTS_SEND: { return rts->phase; } break;
		case RTS_LEAD:
		case RTS_AIR:
		case RTS_TAIL:
		{
			if (now < rts->deadline_us)
			{
				u64 left = rts->deadline_us - now;

				if (left > SERIAL_RTS_SPIN_US)
					return rts->phase;
				os_sleep_us((u32)left);
				continue;
			}
		} break;
		default: { INVALID_CODE_PATH; } break;
		}

		switch (rts->phase)
		{
		case RTS_LEAD:
		{
			rts->phase    = RTS_SEND;
			rts->start_us = now;
		} break;
		case RTS_AIR:
		{
			s64 queued = os_serial_tx_pending(rts->fd);

			if (queued > 0)
			{
				u64 more = rts->char_us ? (u64)queued * rts->char_us : SERIAL_RTS_RECHECK_US;

				rts->deadline_us = now + MAX(more, (u64)SERIAL_RTS_RECHECK_US);
				return RTS_AIR;
			}
			/* A line that cannot report its queue is waited for (short: the air time has passed). */
			if (queued < 0)
				(void)os_serial_drain(rts->fd);
			rts->phase       = RTS_TAIL;
			rts->deadline_us = os_now_us() + rts->rs.delay_after_us;
		} break;
		case RTS_TAIL:
		{
			rts_drive(rts, false);
			rts->phase = RTS_IDLE;
		} break;
		default: { INVALID_CODE_PATH; } break;
		}
	}
}

int
serial_rts_poll_ms(const serial_rts_t* rts)
{
	u64 now = os_now_us();
	u64 left;

	switch (rts->phase)
	{
	case RTS_IDLE:
	case RTS_SEND: { return -1; } break;
	case RTS_LEAD:
	case RTS_AIR:
	case RTS_TAIL:
	{
		left = rts->deadline_us > now ? rts->deadline_us - now : 0;
		/* Wake about a millisecond early; the last stretch is spun by serial_rts_advance(). */
		return left > SERIAL_RTS_SPIN_US ? (int)((left - 1000) / 1000) : 0;
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	return 0;
}

void
serial_rts_abort(serial_rts_t* rts)
{
	if (rts->phase == RTS_IDLE)
		return;
	rts_drive(rts, false);
	rts->phase = RTS_IDLE;
}
