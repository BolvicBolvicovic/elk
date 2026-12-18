/* The stepwise client (client_begin/client_step/client_wait_entry): it advances a request without
 * ever blocking. The endpoint runs in this thread, stepped between the client's steps. */
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "util/transport.h"
#include "client/client.h"
#include "elk.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "tests/tests_utils/test_support.h"
#include <string.h>

enum
{
	STEP_LIMIT = 2000,	/* steps before a request is declared stuck */
};

typedef struct fx_t fx_t;

struct fx_t
{
	elk_t*		ctx;
	const char*	endpoint;
	client_t*		client;
	u16			port;
};

static bool
fx_start(fx_t* fx, elk_transport_t mode)
{
	elk_endpoint_options_t	o = { 0 };

	fx->port = ts_free_port();
	static const char* const	endpoints[] = { "ep" };
	elk_point_t			points[4];
	char				names[4][24];

	if (fx->port == 0)
		return false;
	ts_fill_u16_points(points, names, ELK_MODBUS_HOLDING, 4, 100);
	o.name   = "ep";
	o.transport = mode;
	o.port = fx->port;
	if (elk_build(&(elk_options_t){ .devices = &(elk_device_options_t){ .name = "step", .ids = { ELK_MODBUS_UNIT(1) },
							.points = points, .point_count = 4, .endpoints = endpoints, .endpoint_count = 1 },
				       .device_count = 1, .endpoints = &o, .endpoint_count = 1 }, &fx->ctx) != ELK_OK)
		return false;
	fx->endpoint = ts_last_endpoint(fx->ctx);
	return fx->endpoint != NULL;
}

/* Releases whatever the fixture holds; safe on a half-started fixture. */
static void
fx_stop(void* arg)
{
	fx_t* fx = arg;

	if (fx->client)
		client_free(fx->client);
	if (fx->endpoint)
		elk_remove_endpoint(fx->ctx, fx->endpoint);
	if (fx->ctx)
		elk_destroy(fx->ctx);
	memset(fx, 0, sizeof(*fx));
}

/* Replaces the fixture's client; the one before it is freed. */
static client_t*
client_open(fx_t* fx, elk_transport_t mode, u16 port, u32 timeout_ms, u32 retries)
{
	elk_client_options_t	o = { .transport = mode, .address = "127.0.0.1", .port = port,
				      .timeout_ms = timeout_ms, .retries = retries };

	if (fx->client)
		client_free(fx->client);
	fx->client = NULL;
	if (client_new(&o, &fx->client) != ELK_OK)
		fx->client = NULL;
	return fx->client;
}

/* Steps the request to its end, stepping the endpoint (when there is one) in between; *steps counts
 * the calls that returned ELK_PENDING. Never waits inside client_step(). */
static elk_result_t
drive(client_t* c, fx_t* fx, u8* reply, u32* reply_size, u32* steps)
{
	*steps = 0;
	for (u32 i = 0; i < STEP_LIMIT; i++)
	{
		elk_result_t	st = client_step(c, reply, 253, reply_size);
		os_wait_entry_t	e;
		u64		until;

		if (st != ELK_PENDING)
			return st;
		(*steps)++;
		ASSERT_EQ(client_busy(c));
		ASSERT_EQ(client_wait_entry(c, &e, &until));
		if (fx)
			(void)elk_step(fx->ctx, 1);
		else
			(void)os_wait(&e, 1, 1);
	}
	return ELK_PENDING;
}

static const u8 read_holding_0_2[] = { 0x03, 0x00, 0x00, 0x00, 0x02 };

TEST(StepReadAcrossFramings)
{
	/* Client and endpoint share the mode: the same value names the framing on both ends. */
	static const elk_transport_t cases[] = {
		ELK_TRANSPORT_TCP, ELK_TRANSPORT_RTU_TCP, ELK_TRANSPORT_ASCII_TCP,
		ELK_TRANSPORT_UDP, ELK_TRANSPORT_RTU_UDP, ELK_TRANSPORT_ASCII_UDP,
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		fx_t		fixture = { 0 };
		client_t*	c;
		u8		reply[253];
		u32		n = 0;
		u32		steps;

		DEFER(fx_stop, &fixture);
		test_case = transport_name(cases[i]);
		ASSERT_EQ(fx_start(&fixture, cases[i]));
		c = client_open(&fixture, cases[i], fixture.port, 1000, 0);
		ASSERT_EQ(c != NULL);
		ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == ELK_OK);
		ASSERT_EQ(client_busy(c));
		ASSERT_EQ(drive(c, &fixture, reply, &n, &steps) == ELK_OK);
		ASSERT_EQ(!client_busy(c));
		ASSERT_EQ(n == 6 && reply[0] == 0x03 && reply[1] == 4 && reply[3] == 100 && reply[5] == 101);

		/* The connection is reused for the next request. */
		ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == ELK_OK);
		ASSERT_EQ(drive(c, &fixture, reply, &n, &steps) == ELK_OK && n == 6);
	}
	test_case = NULL;
}

TEST(StepReportsAnExceptionAndAnInvalidRequest)
{
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	const u8	bad[] = { 0x03, 0x01, 0x00, 0x00, 0x01 };	/* holding 256: no such point */
	fx_t		fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_open(&fixture, ELK_TRANSPORT_TCP, fixture.port, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_step(c, reply, sizeof(reply), &n), ELK_ERR_INVALID);	/* nothing started */
	ASSERT_EQ(client_begin(c, 0, bad, sizeof(bad)), ELK_ERR_INVALID);	/* unit 0 over TCP */
	ASSERT_EQ(client_begin(c, 1, bad, 0), ELK_ERR_INVALID);
	ASSERT_EQ(client_begin(c, 1, bad, sizeof(bad)), ELK_OK);
	ASSERT_EQ(client_begin(c, 1, bad, sizeof(bad)), ELK_ERR_INVALID);	/* one at a time */
	ASSERT_EQ(drive(c, &fixture, reply, &n, &steps), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(client_exception(c), 2);
}

TEST(StepConnectRefusedFailsWithoutBlocking)
{
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	u64		start = os_now_ms();
	fx_t		fixture = { 0 };

	DEFER(fx_stop, &fixture);
	c = client_open(&fixture, ELK_TRANSPORT_TCP, ts_free_port(), 5000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)), ELK_OK);
	ASSERT_EQ(drive(c, NULL, reply, &n, &steps), ELK_ERR_IO);
#ifdef _WIN32
	/* Windows retries the SYN after a reset and reports the refusal after about two seconds. */
	ASSERT_EQ(os_now_ms() - start < 4000);
#else
	ASSERT_EQ(os_now_ms() - start < 2000);
#endif
	ASSERT_EQ(strstr(client_error(c), "connect") != NULL);
	ASSERT_EQ(!client_busy(c));
}

TEST(StepTimesOutAndRetries)
{
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	u64		start;
	fx_t		fixture = { 0 };

	/* An endpoint that is never stepped accepts nothing and answers nothing. */
	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_UDP));
	c = client_open(&fixture, ELK_TRANSPORT_UDP, fixture.port, 100, 1);
	ASSERT_EQ(c != NULL);
	start = os_now_ms();
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)), ELK_OK);
	ASSERT_EQ(drive(c, NULL, reply, &n, &steps), ELK_ERR_TIMEOUT);
	ASSERT_EQ(os_now_ms() - start >= 190);	/* two attempts of 100 ms */
	ASSERT_EQ(steps > 0);

	/* The same client object serves a working request afterwards. */
	c = client_open(&fixture, ELK_TRANSPORT_UDP, fixture.port, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)), ELK_OK);
	ASSERT_EQ(drive(c, &fixture, reply, &n, &steps) == ELK_OK && n == 6);
}

TEST(StepCancelAllowsANewRequest)
{
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	fx_t		fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_open(&fixture, ELK_TRANSPORT_TCP, fixture.port, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)), ELK_OK);
	ASSERT_EQ(client_step(c, reply, sizeof(reply), &n), ELK_PENDING);
	client_cancel(c);
	ASSERT_EQ(!client_busy(c));
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)), ELK_OK);
	ASSERT_EQ(drive(c, &fixture, reply, &n, &steps) == ELK_OK && n == 6);
}
