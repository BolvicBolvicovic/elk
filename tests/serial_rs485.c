/* RS-485 line control primitives: driver mode, manual RTS, transmit drain, short sleeps. A PTY has
 * no modem lines and no RS-485 driver, so the line calls must fail there without crashing. */
#include "vtest.h"
#include "mogbus.h"
#include "os/os_serial.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <string.h>

typedef struct pty_t pty_t;

/* A raw PTY: master is the handle under test, slave stays open so the master never hangs up. */
struct pty_t
{
	os_serial_t	master;
	os_serial_t	slave;
	char		name[128];	/* the slave's path, openable as a serial device */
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
	pty_t	p = { OS_SERIAL_INVALID, OS_SERIAL_INVALID, "" };

	p.master = os_serial_open(true, "test", NULL, 19200, 8, PARITY_NONE, 1, &p.slave, p.name,
				  sizeof(p.name));
	return p;
}

TEST(SerialRs485RefusedOnPty)
{
	pty_t		p = pty_open();
	os_rs485_t	on = { .mode = RS485_KERNEL, .delay_before_us = 1000, .delay_after_us = 2000 };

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

/* A context with one device and a server in `mode` on `path`; creation must give `want`. */
static void
rs485_server_attempt(mogbus_mode_t mode, const char* path, mogbus_rs485_t rs485, mogbus_result_t want,
		     const char* error_part)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = NULL;
	mogbus_server_t*	server = NULL;
	mogbus_server_options_t	o = mogbus_server_options_defaults();

	ASSERT_EQ(mogbus_create(&ctx), MOGBUS_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(mogbus_add_device(ctx, 1, "d", &dev), MOGBUS_OK);
	o.mode  = mode;
	o.path  = path;
	o.baud  = 19200;
	o.rs485.mode = rs485;
	ASSERT_EQ(mogbus_server_create(ctx, &o, &server), want);
	DEFER(ts_defer_server_close, &server);
	if (error_part)
		ASSERT_MSG(strstr(mogbus_last_error(ctx), error_part) != NULL, "error: %s", mogbus_last_error(ctx));
}

TEST(ApiRs485ServerKernelModeFailsOnPty)
{
	pty_t p = pty_open();

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	rs485_server_attempt(MOGBUS_MODE_RTU_DEVICE, p.name, MOGBUS_RS485_OFF, MOGBUS_OK, NULL);
	rs485_server_attempt(MOGBUS_MODE_RTU_DEVICE, p.name, MOGBUS_RS485_KERNEL, MOGBUS_ERR_SERIAL, "RS-485");
	rs485_server_attempt(MOGBUS_MODE_ASCII_DEVICE, p.name, MOGBUS_RS485_OFF, MOGBUS_OK, NULL);
	rs485_server_attempt(MOGBUS_MODE_ASCII_DEVICE, p.name, MOGBUS_RS485_KERNEL, MOGBUS_ERR_SERIAL, "RS-485");
}

TEST(ApiRs485ServerCheckRejectsNonDeviceModes)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = NULL;
	mogbus_server_options_t	o = mogbus_server_options_defaults();

	ASSERT_EQ(mogbus_create(&ctx), MOGBUS_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(mogbus_add_device(ctx, 1, "d", &dev), MOGBUS_OK);
	o.rs485.mode = MOGBUS_RS485_KERNEL;
	ASSERT_EQ(mogbus_server_check(ctx, &o), MOGBUS_ERR_INVALID);	/* tcp */
	ASSERT_MSG(strstr(mogbus_last_error(ctx), "rs485") != NULL, "error: %s", mogbus_last_error(ctx));
	o.mode = MOGBUS_MODE_RTU_PTY;
	ASSERT_EQ(mogbus_server_check(ctx, &o), MOGBUS_ERR_INVALID);
	o.mode = MOGBUS_MODE_RTU_DEVICE;
	o.path = "/dev/ttyUSB0";
	ASSERT_EQ(mogbus_server_check(ctx, &o), MOGBUS_OK);
	o.rs485.rts_delay_after_us = 100001;
	ASSERT_EQ(mogbus_server_check(ctx, &o), MOGBUS_ERR_INVALID);
	o.rs485.rts_delay_after_us = 0;
	o.rs485.mode = (mogbus_rs485_t)7;
	ASSERT_EQ(mogbus_server_check(ctx, &o), MOGBUS_ERR_INVALID);
	/* Off ignores the other RS-485 fields in any mode. */
	o.rs485.mode = MOGBUS_RS485_OFF;
	o.rs485.rts_active_low = true;
	o.mode = MOGBUS_MODE_TCP;
	ASSERT_EQ(mogbus_server_check(ctx, &o), MOGBUS_OK);
}

TEST(ApiRs485ClientKernelModeFailsOnPty)
{
	pty_t			p = pty_open();
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c = NULL;

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	o.mode  = MOGBUS_MODE_RTU_DEVICE;
	o.path  = p.name;
	o.baud  = 19200;
	o.rs485.mode = MOGBUS_RS485_KERNEL;
	o.timeout_ms = 200;
	ASSERT_EQ(mogbus_client_open(&o, &c), MOGBUS_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(mogbus_client_connect(c), MOGBUS_ERR_IO);
	ASSERT_MSG(strstr(mogbus_client_last_error(c), "RS-485") != NULL, "error: %s", mogbus_client_last_error(c));
	ASSERT_MSG(strstr(mogbus_client_last_error(c), p.name) != NULL, "error: %s", mogbus_client_last_error(c));
}

TEST(ApiRs485ClientRejectsNonSerialModes)
{
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c = NULL;

	o.rs485.mode = MOGBUS_RS485_KERNEL;
	ASSERT_EQ(mogbus_client_open(&o, &c), MOGBUS_ERR_INVALID);
	ASSERT_EQ(c, NULL);
	o.mode = MOGBUS_MODE_RTU_DEVICE;
	o.path = "/dev/ttyUSB0";
	o.rs485.rts_delay_before_us = 100001;
	ASSERT_EQ(mogbus_client_open(&o, &c), MOGBUS_ERR_INVALID);
	o.rs485.rts_delay_before_us = 100000;
	ASSERT_EQ(mogbus_client_open(&o, &c), MOGBUS_OK);
	mogbus_client_close(c);
}
