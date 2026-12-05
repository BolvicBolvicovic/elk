/* RS-485 line control primitives: driver mode, manual RTS, transmit drain, short sleeps. A PTY has
 * no modem lines and no RS-485 driver, so the line calls must fail there without crashing. */
#include "vtest.h"
#include "os/os_serial.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"

typedef struct pty_t pty_t;

/* A raw PTY: master is the handle under test, slave stays open so the master never hangs up. */
struct pty_t
{
	os_serial_t	master;
	os_serial_t	slave;
};

static void
pty_close(void* arg)
{
	pty_t* p = arg;

	if (p->master != OS_SERIAL_INVALID)
		os_serial_close(p->master);
	if (p->slave != OS_SERIAL_INVALID)
		os_serial_close(p->slave);
}

static pty_t
pty_open(void)
{
	pty_t	p = { OS_SERIAL_INVALID, OS_SERIAL_INVALID };
	char	name[128];

	p.master = os_serial_open(true, "test", NULL, 19200, 8, PARITY_NONE, 1, &p.slave, name,
				  sizeof(name));
	return p;
}

TEST(SerialRs485RefusedOnPty)
{
	pty_t		p = pty_open();
	os_rs485_t	on = { .enabled = true, .delay_before_ms = 1, .delay_after_ms = 2 };

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	ASSERT_EQ(os_serial_rs485(p.master, &on), false);
	ASSERT_EQ(os_serial_rs485(p.slave, &on), false);
	ASSERT_EQ(os_serial_rs485(OS_SERIAL_INVALID, &on), false);
}

TEST(SerialSetRtsRefusedOnPty)
{
	pty_t p = pty_open();

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	ASSERT_EQ(os_serial_set_rts(p.master, true), false);
	ASSERT_EQ(os_serial_set_rts(p.master, false), false);
	ASSERT_EQ(os_serial_set_rts(OS_SERIAL_INVALID, true), false);
}

TEST(SerialDrainAfterWrite)
{
	pty_t		p = pty_open();
	const char	msg[] = "rs485";
	char		buf[16];

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	ASSERT_EQ(os_serial_write(p.slave, msg, sizeof(msg)), (s64)sizeof(msg));
	ASSERT_EQ(os_serial_drain(p.slave), true);
	/* Read the bytes back so the PTY queue is empty again. */
	ASSERT_EQ(os_serial_read(p.master, buf, sizeof(buf)), (s64)sizeof(msg));
	ASSERT_EQ(os_serial_drain(OS_SERIAL_INVALID), false);
}

TEST(SerialTxPendingOnPty)
{
	pty_t	p = pty_open();
	s64	n;

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	n = os_serial_tx_pending(p.master);
	ASSERT_MSG(n >= -1, "tx_pending %lld", (long long)n);
	/* Linux answers TIOCOUTQ on a PTY: nothing is queued yet. */
	ASSERT_EQ(n, 0);
	ASSERT_EQ(os_serial_tx_pending(OS_SERIAL_INVALID), -1);
}

TEST(SleepUsWaitsAtLeastRequested)
{
	u64 t0 = os_now_us();
	u64 slept;

	os_sleep_us(20000);
	slept = os_now_us() - t0;
	ASSERT_MSG(slept >= 20000, "slept %llu us", (unsigned long long)slept);
	ASSERT_MSG(slept < 2000000, "slept %llu us", (unsigned long long)slept);
	t0 = os_now_us();
	os_sleep_us(0);
	ASSERT_MSG(os_now_us() - t0 < 1000000, "zero sleep blocked");
}
