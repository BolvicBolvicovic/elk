/* RS-485 line control primitives: driver mode, manual RTS, transmit drain, short sleeps. A PTY has
 * no modem lines and no RS-485 driver, so the line calls must fail there without crashing. */
#include "vtest.h"
#include "elk.h"
#include "modbus/ascii.h"
#include "modbus/rtu.h"
#include "os/os_serial.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

typedef struct pty_t pty_t;

/* A FreeBSD PTY master accepts the modem-line ioctls (TIOCMBIS/TIOCMBIC) that a Linux or macOS one
 * refuses, so the tests that expect a refusal cannot run there. */
#if defined(__FreeBSD__)
#define PTY_TAKES_RTS 1
#else
#define PTY_TAKES_RTS 0
#endif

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

	if (PTY_TAKES_RTS)
	{
		fprintf(stderr, "skipped: this PTY accepts the modem-line ioctls (FreeBSD)\n");
		return;
	}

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
#if defined(__linux__)
	ASSERT_EQ(os_serial_drain(p.slave), true);
	/* Read the bytes back so the PTY queue is empty again. */
	ASSERT_EQ(os_serial_read(p.master, buf, sizeof(buf)), (s64)sizeof(msg));
#else
	/* tcdrain on a macOS/BSD PTY slave waits until the master has read the bytes. */
	ASSERT_EQ(os_serial_read(p.master, buf, sizeof(buf)), (s64)sizeof(msg));
	ASSERT_EQ(os_serial_drain(p.slave), true);
#endif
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
#if defined(__linux__)
	/* Linux answers TIOCOUTQ on a PTY: nothing is queued yet. */
	ASSERT_EQ(n, 0);
#endif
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

/* A context with one device and an endpoint in `mode` on `path`; creation must give `want`. */
static void
rs485_server_attempt(elk_transport_t mode, const char* path, elk_rs485_t rs485, elk_result_t want,
		     const char* error_part)
{
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_endpoint_t*	endpoint = NULL;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "d", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, dev, "ep"), ELK_OK);
	o.id    = "ep";
	o.transport  = mode;
	o.path  = path;
	o.baud  = 19200;
	o.rs485.mode = rs485;
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), want);
	DEFER(ts_defer_endpoint_close, &endpoint);
	if (error_part)
		ASSERT_MSG(strstr(elk_last_error(ctx), error_part) != NULL, "error: %s", elk_last_error(ctx));
}

TEST(ApiRs485ServerKernelModeFailsOnPty)
{
	pty_t p = pty_open();

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	rs485_server_attempt(ELK_TRANSPORT_RTU_DEVICE, p.name, ELK_RS485_OFF, ELK_OK, NULL);
	rs485_server_attempt(ELK_TRANSPORT_RTU_DEVICE, p.name, ELK_RS485_KERNEL, ELK_ERR_SERIAL, "RS-485");
	rs485_server_attempt(ELK_TRANSPORT_ASCII_DEVICE, p.name, ELK_RS485_OFF, ELK_OK, NULL);
	rs485_server_attempt(ELK_TRANSPORT_ASCII_DEVICE, p.name, ELK_RS485_KERNEL, ELK_ERR_SERIAL, "RS-485");
	/* Manual RTS needs the modem line (or a callback): a PTY has none. */
	if (PTY_TAKES_RTS)
	{
		fprintf(stderr, "skipped the RTS attempts: this PTY accepts the modem-line ioctls (FreeBSD)\n");
		return;
	}
	rs485_server_attempt(ELK_TRANSPORT_RTU_DEVICE, p.name, ELK_RS485_RTS, ELK_ERR_SERIAL, "RS-485 RTS");
	rs485_server_attempt(ELK_TRANSPORT_ASCII_DEVICE, p.name, ELK_RS485_RTS, ELK_ERR_SERIAL, "RS-485 RTS");
}

TEST(ApiRs485ServerCheckRejectsNonDeviceModes)
{
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "d", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, dev, "ep"), ELK_OK);
	o.id = "ep";
	o.rs485.mode = ELK_RS485_KERNEL;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);	/* tcp */
	ASSERT_MSG(strstr(elk_last_error(ctx), "rs485") != NULL, "error: %s", elk_last_error(ctx));
	o.transport = ELK_TRANSPORT_RTU_PTY;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);
	o.transport = ELK_TRANSPORT_RTU_DEVICE;
	o.path = "/dev/ttyUSB0";
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);
	o.rs485.rts_delay_after_us = 100001;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);
	o.rs485.rts_delay_after_us = 0;
	o.rs485.mode = (elk_rs485_t)7;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);
	/* Off ignores the other RS-485 fields in any mode. */
	o.rs485.mode = ELK_RS485_OFF;
	o.rs485.rts_active_low = true;
	o.transport = ELK_TRANSPORT_TCP;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);
	/* Manual RTS is a device-mode feature like the kernel mode. */
	o.rs485.mode = ELK_RS485_RTS;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);
	o.transport = ELK_TRANSPORT_ASCII_PTY;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);
	o.transport = ELK_TRANSPORT_ASCII_DEVICE;
	o.path = "/dev/ttyUSB0";
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);
}

static void
rts_nop(void* user, bool transmit)
{
	(void)user;
	(void)transmit;
}

TEST(ApiRs485CallbackNeedsRtsMode)
{
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	elk_client_options_t	co = elk_client_options_defaults();
	elk_client_t*	c = NULL;

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "d", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, dev, "ep"), ELK_OK);
	o.id = "ep";
	o.transport = ELK_TRANSPORT_RTU_DEVICE;
	o.path = "/dev/ttyUSB0";
	o.rs485.set_rts = rts_nop;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);	/* mode off */
	o.rs485.mode = ELK_RS485_KERNEL;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_ERR_INVALID);
	o.rs485.mode = ELK_RS485_RTS;
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);

	co.transport = ELK_TRANSPORT_RTU_DEVICE;
	co.path = "/dev/ttyUSB0";
	co.rs485.set_rts = rts_nop;
	ASSERT_EQ(elk_client_open(&co, &c), ELK_ERR_INVALID);
	co.rs485.mode = ELK_RS485_KERNEL;
	ASSERT_EQ(elk_client_open(&co, &c), ELK_ERR_INVALID);
	co.rs485.mode = ELK_RS485_RTS;
	ASSERT_EQ(elk_client_open(&co, &c), ELK_OK);
	elk_client_close(c);
}

/* What a callback saw: its state, when, and how many bytes the bus (the PTY master) had received. */
enum
{
	BUS_EVENTS_MAX = 16,
	BUS_BAUD       = 19200,
	RTS_BEFORE_US  = 4000,
	RTS_AFTER_US   = 3000,
};

typedef struct rts_event_t rts_event_t;
typedef struct rts_bus_t rts_bus_t;

struct rts_event_t
{
	bool	transmit;
	u64	us;
	u32	bus_bytes;
};

struct rts_bus_t
{
	os_serial_t	master;
	bool		drain;		/* read the master on every call (the endpoint tests) */
	u8		rx[512];
	u32		rx_len;
	rts_event_t	events[BUS_EVENTS_MAX];
	u32		count;
};

static void
bus_rts(void* user, bool transmit)
{
	rts_bus_t*	b = user;
	s64		n;

	if (b->drain)
	{
		n = os_serial_read(b->master, b->rx + b->rx_len, sizeof(b->rx) - b->rx_len);
		if (n > 0)
			b->rx_len += (u32)n;
	}
	if (b->count < BUS_EVENTS_MAX)
		b->events[b->count++] = (rts_event_t){ transmit, os_now_us(), b->rx_len };
}

static elk_rs485_options_t
bus_options(rts_bus_t* bus)
{
	return (elk_rs485_options_t){ .mode = ELK_RS485_RTS, .rts_delay_before_us = RTS_BEFORE_US,
					 .rts_delay_after_us = RTS_AFTER_US, .set_rts = bus_rts,
					 .set_rts_user = bus };
}

/* A device-mode endpoint on a PTY slave with the callback; the master writes `request`, and the
 * reply must be bracketed: RTS up before its first byte reaches the master, down after its last,
 * no sooner than the delays and its air time allow. */
static void
rts_server_exchange(elk_transport_t mode, const u8* request, u32 request_len)
{
#if !defined(__linux__)
	/* The endpoint waits for the reply to leave the line (TIOCOUTQ/tcdrain) before it releases RTS.
	 * A macOS/BSD PTY keeps the bytes queued until the master reads them, and this single-threaded
	 * test reads the master only inside the RTS callback, so the release never comes. */
	(void)mode;
	(void)request;
	(void)request_len;
	fprintf(stderr, "skipped: needs a PTY whose output drains without a reader (Linux)\n");
	return;
#else
	pty_t			p = pty_open();
	rts_bus_t		bus = { .drain = true };
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_endpoint_t*	endpoint = NULL;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	u64			t0;
	u64			air_us;

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	bus.master = p.master;
	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "d", &dev), ELK_OK);
	ASSERT_EQ(ts_add_u16_points(ctx, dev, ELK_HOLDING, 1, 100));
	ASSERT_EQ(elk_device_add_endpoint(ctx, dev, "ep"), ELK_OK);
	o.id    = "ep";
	o.transport  = mode;
	o.path  = p.name;
	o.baud  = BUS_BAUD;
	o.rs485 = bus_options(&bus);
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	DEFER(ts_defer_endpoint_close, &endpoint);
	/* The line starts in the receive state. */
	ASSERT_EQ(bus.count, 1);
	ASSERT_EQ(bus.events[0].transmit, false);

	ASSERT_EQ(os_serial_write(p.master, request, request_len), (s64)request_len);
	t0 = os_now_us();
	while (bus.count < 3 &&
	       os_now_us() - t0 < 3000000)
		(void)elk_endpoint_step(endpoint, 5);
	ASSERT_EQ(bus.count, 3);
	ASSERT_EQ(bus.events[1].transmit, true);
	ASSERT_EQ(bus.events[2].transmit, false);
	/* Nothing on the bus when RTS went up; the whole reply when it went down. */
	ASSERT_EQ(bus.events[1].bus_bytes, 0);
	ASSERT_MSG(bus.events[2].bus_bytes >= 7, "reply of %u bytes", bus.events[2].bus_bytes);
	air_us = (u64)bus.events[2].bus_bytes * 10 * 1000000 / BUS_BAUD;
	ASSERT_MSG(bus.events[2].us >= bus.events[1].us + RTS_BEFORE_US + air_us + RTS_AFTER_US,
		   "RTS up for %llu us, wanted at least %llu",
		   (unsigned long long)(bus.events[2].us - bus.events[1].us),
		   (unsigned long long)(RTS_BEFORE_US + air_us + RTS_AFTER_US));
	/* The endpoint is idle again and RTS stays released. */
	for (u32 i = 0; i < 5; i++)
		(void)elk_endpoint_step(endpoint, 5);
	ASSERT_EQ(bus.count, 3);
#endif
}

TEST(ApiRs485RtsCallbackBracketsRtuReply)
{
	u8	pdu[5] = { 3, 0, 0, 0, 1 };
	u8	frame[MODBUS_RTU_MAX_FRAME];

	rts_server_exchange(ELK_TRANSPORT_RTU_DEVICE, frame, modbus_rtu_encode(frame, 1, pdu, 5));
}

TEST(ApiRs485RtsCallbackBracketsAsciiReply)
{
	u8	pdu[5] = { 3, 0, 0, 0, 1 };
	u8	frame[MODBUS_ASCII_MAX_FRAME];

	rts_server_exchange(ELK_TRANSPORT_ASCII_DEVICE, frame, modbus_ascii_encode(frame, 1, pdu, 5));
}

/* The PTY master as a device: waits for the whole request, then answers (or stays silent). */
typedef struct peer_t peer_t;

struct peer_t
{
	os_serial_t	master;
	u32		request_len;
	u8		reply[16];
	u32		reply_len;	/* 0: stay silent */
	atomic_bool	stop;
	atomic_ullong	first_us;	/* when the first request byte arrived; 0 = none yet */
};

static void*
peer_run(void* arg)
{
	peer_t*	peer = arg;
	u8	buf[64];
	u32	got = 0;

	while (!atomic_load(&peer->stop) &&
	       got < peer->request_len)
	{
		s64 n = os_serial_read(peer->master, buf + got, sizeof(buf) - got);

		if (n > 0)
		{
			if (got == 0)
				atomic_store(&peer->first_us, os_now_us());
			got += (u32)n;
		}
		else
			os_sleep_us(300);
	}
	if (got >= peer->request_len &&
	    peer->reply_len)
		(void)os_serial_write(peer->master, peer->reply, peer->reply_len);
	return NULL;
}

/* One read-holding-register request by a client with the callback against a PTY peer. */
static void
rts_client_exchange(u32 baud, u32 timeout_ms, bool peer_answers, elk_result_t want)
{
	pty_t			p = pty_open();
	peer_t			peer = { .request_len = 8 };
	rts_bus_t		bus = { .drain = false };
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*	c = NULL;
	pthread_t		thread;
	uint16_t		regs[1] = { 0 };
	u8			pdu[4] = { 3, 2, 0x12, 0x34 };
	elk_result_t		rc;
	u64			air_us = 8ull * 10 * 1000000 / baud;

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	peer.master = p.master;
	if (peer_answers)
		peer.reply_len = modbus_rtu_encode(peer.reply, 1, pdu, 4);
	o.transport  = ELK_TRANSPORT_RTU_DEVICE;
	o.path  = p.name;
	o.baud  = baud;
	o.timeout_ms = timeout_ms;
	o.rs485 = bus_options(&bus);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_connect(c), ELK_OK);
	ASSERT_EQ(bus.count, 1);
	ASSERT_EQ(bus.events[0].transmit, false);

	ASSERT_EQ(pthread_create(&thread, NULL, peer_run, &peer), 0);
	rc = elk_client_read_holding_registers(c, 1, 0, 1, regs);
	atomic_store(&peer.stop, true);
	pthread_join(thread, NULL);
	ASSERT_MSG(rc == want, "result %d (%s)", (int)rc, elk_client_last_error(c));
	if (want == ELK_OK)
		ASSERT_EQ(regs[0], 0x1234);

	ASSERT_EQ(bus.count, 3);
	ASSERT_EQ(bus.events[1].transmit, true);
	ASSERT_EQ(bus.events[2].transmit, false);
	/* RTS is up before the first request byte reaches the bus, and down only after the delays and
	 * the air time of the request. */
	ASSERT_MSG(atomic_load(&peer.first_us) >= bus.events[1].us, "request seen before RTS went up");
	ASSERT_MSG(bus.events[2].us >= bus.events[1].us + RTS_BEFORE_US + air_us + RTS_AFTER_US,
		   "RTS up for %llu us, wanted at least %llu",
		   (unsigned long long)(bus.events[2].us - bus.events[1].us),
		   (unsigned long long)(RTS_BEFORE_US + air_us + RTS_AFTER_US));
	if (!peer_answers)
	{
		/* The reply timeout runs from the release, not from the write. */
		u64 end = os_now_us();

		ASSERT_MSG(end + 5000 >= bus.events[2].us + (u64)timeout_ms * 1000,
			   "gave up %llu us after the release, timeout %u ms",
			   (unsigned long long)(end - bus.events[2].us), timeout_ms);
	}
}

TEST(ApiRs485RtsClientBracketsRequest)
{
	rts_client_exchange(19200, 1000, true, ELK_OK);
}

TEST(ApiRs485RtsClientTimeoutStartsAtRelease)
{
	/* 300 baud: the request alone takes about 267 ms on the line, more than the timeout. */
	rts_client_exchange(300, 200, true, ELK_OK);
	rts_client_exchange(2400, 150, false, ELK_ERR_TIMEOUT);
}

TEST(ApiRs485ClientKernelModeFailsOnPty)
{
	pty_t			p = pty_open();
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*	c = NULL;

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	o.transport  = ELK_TRANSPORT_RTU_DEVICE;
	o.path  = p.name;
	o.baud  = 19200;
	o.rs485.mode = ELK_RS485_KERNEL;
	o.timeout_ms = 200;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_MSG(strstr(elk_client_last_error(c), "RS-485") != NULL, "error: %s", elk_client_last_error(c));
	ASSERT_MSG(strstr(elk_client_last_error(c), p.name) != NULL, "error: %s", elk_client_last_error(c));
}

TEST(ApiRs485ClientRtsModeFailsOnPty)
{
	pty_t			p = pty_open();
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*	c = NULL;

	DEFER(pty_close, &p);
	ASSERT_MSG(p.master != OS_SERIAL_INVALID, "no PTY");
	if (PTY_TAKES_RTS)
	{
		fprintf(stderr, "skipped: this PTY accepts the modem-line ioctls (FreeBSD)\n");
		return;
	}
	o.path  = p.name;
	o.baud  = 19200;
	o.rs485.mode = ELK_RS485_RTS;
	o.timeout_ms = 200;
	for (u32 i = 0; i < 2; i++)
	{
		o.transport = i ? ELK_TRANSPORT_ASCII_DEVICE : ELK_TRANSPORT_RTU_DEVICE;
		ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
		DEFER(ts_defer_client_close, &c);
		ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
		ASSERT_MSG(strstr(elk_client_last_error(c), "RS-485 RTS control refused by") != NULL,
			   "error: %s", elk_client_last_error(c));
		elk_client_close(c);
		c = NULL;
	}
}

TEST(ApiRs485ClientRejectsNonSerialModes)
{
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*	c = NULL;

	o.rs485.mode = ELK_RS485_KERNEL;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
	ASSERT_EQ(c, NULL);
	o.transport = ELK_TRANSPORT_RTU_DEVICE;
	o.path = "/dev/ttyUSB0";
	o.rs485.rts_delay_before_us = 100001;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
	o.rs485.rts_delay_before_us = 100000;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	elk_client_close(c);
}
