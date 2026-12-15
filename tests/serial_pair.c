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
		(void)elk_endpoint_step(p->ctx, p->endpoint, 5);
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
pair_round_trip(elk_transport_t mode)
{
	char			a[256];
	char			b[256];
	pair_t			fixture = { 0 };
	elk_endpoint_options_t so = elk_endpoint_options_defaults();
	elk_client_options_t co = elk_client_options_defaults();
	elk_client_t*	c = NULL;
	uint16_t		regs[PAIR_HOLDING_COUNT];
	uint16_t		w[2] = { 7, 8 };
	uint8_t			coils[PAIR_COIL_COUNT];

	if (!pair_paths(a, b, sizeof(a)))
		return;
	DEFER(pair_stop, &fixture);
	ASSERT_EQ(elk_create(&fixture.ctx), ELK_OK);
	ASSERT_EQ(elk_add_device(fixture.ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "pair"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(fixture.ctx, "pair", "pair"), ELK_OK);
	ASSERT_EQ(ts_add_u16_points(fixture.ctx, "pair", ELK_HOLDING, PAIR_HOLDING_COUNT, PAIR_HOLDING_BASE));
	for (u32 i = 0; i < PAIR_COIL_COUNT; i++)
	{
		elk_point_t p = { .name = ts_point_name(ELK_COIL, i), .id.modbus.space = ELK_COIL, .id.modbus.address = i, .type = ELK_TYPE_BOOL, .value.as_bool = i % 2, .readable = true };

		ASSERT_EQ(elk_device_add_point(fixture.ctx, "pair", &p), ELK_OK);
	}

	so.id = "pair";
	so.transport = mode;
	so.path = a;
	so.baud = PAIR_BAUD;
	ASSERT_EQ(ts_endpoint_create(fixture.ctx, &so, &fixture.endpoint), ELK_OK);
	atomic_store(&fixture.stop, false);
	fixture.serving = pthread_create(&fixture.thread, NULL, pair_serve, &fixture) == 0;
	ASSERT_EQ(fixture.serving);

	co.transport       = mode;
	co.path       = b;
	co.baud       = PAIR_BAUD;
	co.timeout_ms = PAIR_TIMEOUT_MS;
	ASSERT_EQ(elk_client_open(&co, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_connect(c), ELK_OK);

	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, PAIR_HOLDING_COUNT, regs), ELK_OK);
	for (u32 i = 0; i < PAIR_HOLDING_COUNT; i++)
		ASSERT_EQ(regs[i], PAIR_HOLDING_BASE + i);

	ASSERT_EQ(ts_write_register(c, 1, 0, 42), ELK_OK);
	ASSERT_EQ(elk_device_read(fixture.ctx, "pair", ELK_HOLDING, 0, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 42);

	ASSERT_EQ(ts_write_registers(c, 1, 2, 2, w), ELK_OK);
	ASSERT_EQ(elk_device_read(fixture.ctx, "pair", ELK_HOLDING, 2, 2, regs), ELK_OK);
	ASSERT_EQ(regs[0], 7);
	ASSERT_EQ(regs[1], 8);

	ASSERT_EQ(ts_read_coils(c, 1, 0, PAIR_COIL_COUNT, coils), ELK_OK);
	for (u32 i = 0; i < PAIR_COIL_COUNT; i++)
		ASSERT_EQ(coils[i], i % 2);

	ASSERT_EQ(ts_read_holding_registers(c, 1, 900, 1, regs), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_last_exception(c), 2);
}

TEST(SerialPairRtuRoundTrip)
{
	pair_round_trip(ELK_TRANSPORT_RTU_DEVICE);
}

TEST(SerialPairAsciiRoundTrip)
{
	pair_round_trip(ELK_TRANSPORT_ASCII_DEVICE);
}

TEST(SerialPairMissingPortFailsAtConnect)
{
#ifdef _WIN32
	const char*		path = "COM250";
#else
	const char*		path = "/nonexistent/tty";
#endif
	elk_client_options_t o = elk_client_options_defaults();
	elk_client_t*	c = NULL;

	o.transport = ELK_TRANSPORT_RTU_DEVICE;
	o.path = path;
	o.baud = PAIR_BAUD;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_MSG(strstr(elk_client_last_error(c), path) != NULL, "error: %s", elk_client_last_error(c));
}
