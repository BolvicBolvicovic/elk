/* An endpoint and a client in the serial device modes (rtu-device, ascii-device) on the two ends of
 * a null-modem pair: two real serial ports joined by a cable, a COM port pair, or two PTYs bridged
 * by tools/serial_pair.py. The ends come from ELK_TEST_SERIAL_PAIR="A,B" (endpoint on A, client
 * on B); without it the round-trip tests pass without doing anything. Public API only, so the
 * suite also builds and runs on Windows (COM ports, or Wine with dosdevices links). */
#include "vtest.h"
#include "elk.h"
#include "tests/tests_utils/test_support.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
	PAIR_BAUD		= 19200,
	PAIR_TIMEOUT_MS		= 2000,
	PAIR_HOLDING_COUNT	= 4,
	PAIR_HOLDING_BASE	= 500,
	PAIR_COIL_COUNT		= 8,
};

typedef struct pair_t pair_t;

/* The endpoint end, stepped by its own thread while the client blocks on the other end. */
struct pair_t
{
	elk_t*		ctx;
	const char*	endpoint;
	pthread_t		thread;
	bool			serving;
	atomic_bool		stop;
};

/* Splits ELK_TEST_SERIAL_PAIR into a and b; false (with a note printed once) when unset. */
static bool
pair_paths(char* a, char* b, size_t cap)
{
	static bool	noted;
	const char*	env = getenv("ELK_TEST_SERIAL_PAIR");
	const char*	comma = env ? strchr(env, ',') : NULL;

	if (!comma || (size_t)(comma - env) >= cap || strlen(comma + 1) >= cap)
	{
		if (!noted)
			printf("serial_pair: ELK_TEST_SERIAL_PAIR=\"A,B\" unset, round trips skipped "
			       "(see tools/serial_pair.py)\n");
		noted = true;
		return false;
	}
	memcpy(a, env, (size_t)(comma - env));
	a[comma - env] = '\0';
	strcpy(b, comma + 1);
	return true;
}

static void*
pair_serve(void* arg)
{
	pair_t* p = arg;

	while (!atomic_load(&p->stop))
		(void)elk_step(p->ctx, 5);
	return NULL;
}

static void
pair_stop(void* arg)
{
	pair_t* p = arg;

	if (p->serving)
	{
		atomic_store(&p->stop, true);
		pthread_join(p->thread, NULL);
		p->serving = false;
	}
	if (p->endpoint)
		elk_remove_endpoint(p->ctx, p->endpoint);
	p->endpoint = NULL;
	ts_defer_destroy(&p->ctx);
}

/* Holding 0-3 = 500+i and coils 0-7 (odd on) on unit 1, served in `mode` on A; a client in the
 * same mode on B reads and writes them. */
static void
pair_round_trip(transport_t mode)
{
	char			a[256];
	char			b[256];
	pair_t			fixture = { 0 };
	elk_endpoint_t so = { 0 };
	elk_client_options_t co = { 0 };
	elk_client_t*	c = NULL;
	uint16_t		regs[PAIR_HOLDING_COUNT];
	uint16_t		w[2] = { 7, 8 };
	uint8_t			coils[PAIR_COIL_COUNT];

	if (!pair_paths(a, b, sizeof(a)))
		return;
	DEFER(pair_stop, &fixture);
	elk_point_t		points[PAIR_HOLDING_COUNT + PAIR_COIL_COUNT];
	char			names[PAIR_HOLDING_COUNT + PAIR_COIL_COUNT][24];
	static const char* const endpoints[] = { "pair" };

	ts_fill_u16_points(points, names, ELK_MODBUS_HOLDING, PAIR_HOLDING_COUNT, PAIR_HOLDING_BASE);
	for (u32 i = 0; i < PAIR_COIL_COUNT; i++)
	{
		points[PAIR_HOLDING_COUNT + i] = ts_point(ELK_MODBUS_COIL, i, i % 2);
		snprintf(names[PAIR_HOLDING_COUNT + i], sizeof(names[0]), "%s", points[PAIR_HOLDING_COUNT + i].name);
		points[PAIR_HOLDING_COUNT + i].name = names[PAIR_HOLDING_COUNT + i];
	}

	so.name = "pair";
	ts_endpoint_transport(&so, mode);
	so.link.serial.path = a;
	so.modbus.baud = PAIR_BAUD;
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &(elk_device_t){ .name = "pair", .ids = { ELK_MODBUS_UNIT(1) },
						     .points = points, .point_count = PAIR_HOLDING_COUNT + PAIR_COIL_COUNT,
						     .endpoints = endpoints, .endpoint_count = 1 },
					     .device_count = 1, .endpoints = &so, .endpoint_count = 1 }, &fixture.ctx), ELK_OK);
	fixture.endpoint = ts_last_endpoint(fixture.ctx);
	atomic_store(&fixture.stop, false);
	fixture.serving = pthread_create(&fixture.thread, NULL, pair_serve, &fixture) == 0;
	ASSERT_EQ(fixture.serving);

	ts_client_transport(&co, mode);
	co.link.serial.path       = b;
	co.link.serial.baud       = PAIR_BAUD;
	co.timeout_ms = PAIR_TIMEOUT_MS;
	ASSERT_EQ(elk_client_open(&co, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_connect(c), ELK_OK);

	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, PAIR_HOLDING_COUNT, regs), ELK_OK);
	for (u32 i = 0; i < PAIR_HOLDING_COUNT; i++)
		ASSERT_EQ(regs[i], PAIR_HOLDING_BASE + i);

	ASSERT_EQ(ts_write_register(c, 1, 0, 42), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(fixture.ctx, "pair", ELK_MODBUS_HOLDING, 0, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 42);

	ASSERT_EQ(ts_write_registers(c, 1, 2, 2, w), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(fixture.ctx, "pair", ELK_MODBUS_HOLDING, 2, 2, regs), ELK_OK);
	ASSERT_EQ(regs[0], 7);
	ASSERT_EQ(regs[1], 8);

	ASSERT_EQ(ts_read_coils(c, 1, 0, PAIR_COIL_COUNT, coils), ELK_OK);
	for (u32 i = 0; i < PAIR_COIL_COUNT; i++)
		ASSERT_EQ(coils[i], i % 2);

	ASSERT_EQ(ts_read_holding_registers(c, 1, 900, 1, regs), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 2);
}

TEST(SerialPairRtuRoundTrip)
{
	pair_round_trip(XPORT_RTU_DEVICE);
}

TEST(SerialPairAsciiRoundTrip)
{
	pair_round_trip(XPORT_ASCII_DEVICE);
}

TEST(SerialPairMissingPortFailsAtConnect)
{
#ifdef _WIN32
	const char*		path = "COM250";
#else
	const char*		path = "/nonexistent/tty";
#endif
	elk_client_options_t o = { 0 };
	elk_client_t*	c = NULL;

	o.link.kind = ELK_LINK_SERIAL; o.framing = ELK_FRAMING_MODBUS_RTU;
	o.link.serial.path = path;
	o.link.serial.baud = PAIR_BAUD;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_MSG(strstr(elk_client_last_error(c), path) != NULL, "error: %s", elk_client_last_error(c));
}
