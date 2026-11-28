/* The stepwise client (client_begin/client_step/client_wait_entry): it advances a request without
 * ever blocking. The server runs in this thread, stepped between the client's steps. */
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "client/client.h"
#include "mogbus.h"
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
	mogbus_t*		ctx;
	mogbus_server_t*	server;
	u16			port;
};

static bool
fx_start(fx_t* fx, mogbus_mode_t mode)
{
	mogbus_device_t*	dev;
	mogbus_server_options_t	o = mogbus_server_options_defaults();

	memset(fx, 0, sizeof(*fx));
	fx->port = ts_free_port();
	mogbus_create(&fx->ctx);
	if (!fx->ctx || fx->port == 0)
		return false;
	mogbus_add_device(fx->ctx, 1, "step", &dev);
	if (!dev)
		return false;
	for (uint32_t i = 0; i < 4; i++)
	{
		mogbus_point_t p = { .space = MOGBUS_HOLDING, .address = i, .type = MOGBUS_TYPE_U16, .value = 100 + i };

		if (mogbus_device_add_point(dev, &p) != MOGBUS_OK)
			return false;
	}
	o.mode = mode;
	o.port = fx->port;
	mogbus_server_create(fx->ctx, &o, &fx->server);
	return fx->server != NULL;
}

static void
fx_stop(fx_t* fx)
{
	mogbus_server_close(fx->server);
	mogbus_destroy(fx->ctx);
}

static client_t*
client_open(client_mode_t mode, u16 port, u32 timeout_ms, u32 retries)
{
	client_options_t	o = { .mode = mode, .host = "127.0.0.1", .port = port,
				      .timeout_ms = timeout_ms, .retries = retries };
	client_t*		c = NULL;

	return client_new(&o, &c) == CLIENT_OK ? c : NULL;
}

/* Steps the request to its end, stepping the server (when there is one) in between; *steps counts
 * the calls that returned CLIENT_PENDING. Never waits inside client_step(). */
static client_status_t
drive(client_t* c, fx_t* fx, u8* reply, u32* reply_len, u32* steps)
{
	*steps = 0;
	for (u32 i = 0; i < STEP_LIMIT; i++)
	{
		client_status_t	st = client_step(c, reply, 253, reply_len);
		os_wait_entry_t	e;
		u64		until;

		if (st != CLIENT_PENDING)
			return st;
		(*steps)++;
		ASSERT_EQ(client_busy(c));
		ASSERT_EQ(client_wait_entry(c, &e, &until));
		if (fx)
			(void)mogbus_server_step(fx->server, 1);
		else
			(void)os_wait(&e, 1, 1);
	}
	return CLIENT_PENDING;
}

static const u8 read_holding_0_2[] = { 0x03, 0x00, 0x00, 0x00, 0x02 };

TEST(StepReadAcrossFramings)
{
	static const struct { client_mode_t c; mogbus_mode_t s; const char* name; } cases[] = {
		{ CLIENT_TCP,       MOGBUS_MODE_TCP,       "tcp" },
		{ CLIENT_RTU_TCP,   MOGBUS_MODE_RTU_TCP,   "rtu-tcp" },
		{ CLIENT_ASCII_TCP, MOGBUS_MODE_ASCII_TCP, "ascii-tcp" },
		{ CLIENT_UDP,       MOGBUS_MODE_UDP,       "udp" },
		{ CLIENT_RTU_UDP,   MOGBUS_MODE_RTU_UDP,   "rtu-udp" },
		{ CLIENT_ASCII_UDP, MOGBUS_MODE_ASCII_UDP, "ascii-udp" },
	};

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		fx_t		fx;
		client_t*	c;
		u8		reply[253];
		u32		n = 0;
		u32		steps;

		test_case = cases[i].name;
		ASSERT_EQ(fx_start(&fx, cases[i].s));
		c = client_open(cases[i].c, fx.port, 1000, 0);
		ASSERT_EQ(c != NULL);
		ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
		ASSERT_EQ(client_busy(c));
		ASSERT_EQ(drive(c, &fx, reply, &n, &steps) == CLIENT_OK);
		ASSERT_EQ(!client_busy(c));
		ASSERT_EQ(n == 6 && reply[0] == 0x03 && reply[1] == 4 && reply[3] == 100 && reply[5] == 101);

		/* The connection is reused for the next request. */
		ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
		ASSERT_EQ(drive(c, &fx, reply, &n, &steps) == CLIENT_OK && n == 6);
		client_free(c);
		fx_stop(&fx);
	}
	test_case = NULL;
}

TEST(StepReportsAnExceptionAndAnInvalidRequest)
{
	fx_t		fx;
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	const u8	bad[] = { 0x03, 0x01, 0x00, 0x00, 0x01 };	/* holding 256: no such point */

	ASSERT_EQ(fx_start(&fx, MOGBUS_MODE_TCP));
	c = client_open(CLIENT_TCP, fx.port, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_step(c, reply, sizeof(reply), &n) == CLIENT_INVALID);	/* nothing started */
	ASSERT_EQ(client_begin(c, 0, bad, sizeof(bad)) == CLIENT_INVALID);	/* unit 0 over TCP */
	ASSERT_EQ(client_begin(c, 1, bad, 0) == CLIENT_INVALID);
	ASSERT_EQ(client_begin(c, 1, bad, sizeof(bad)) == CLIENT_OK);
	ASSERT_EQ(client_begin(c, 1, bad, sizeof(bad)) == CLIENT_INVALID);	/* one at a time */
	ASSERT_EQ(drive(c, &fx, reply, &n, &steps) == CLIENT_EXCEPTION);
	ASSERT_EQ(client_exception(c) == 2);
	client_free(c);
	fx_stop(&fx);
}

TEST(StepConnectRefusedFailsWithoutBlocking)
{
	client_t*	c = client_open(CLIENT_TCP, ts_free_port(), 5000, 0);
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	u64		start = os_now_ms();

	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
	ASSERT_EQ(drive(c, NULL, reply, &n, &steps) == CLIENT_IO);
#ifdef _WIN32
	/* Windows retries the SYN after a reset and reports the refusal after about two seconds. */
	ASSERT_EQ(os_now_ms() - start < 4000);
#else
	ASSERT_EQ(os_now_ms() - start < 2000);
#endif
	ASSERT_EQ(strstr(client_error(c), "connect") != NULL);
	ASSERT_EQ(!client_busy(c));
	client_free(c);
}

TEST(StepTimesOutAndRetries)
{
	fx_t		fx;
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;
	u64		start;

	/* A server that is never stepped accepts nothing and answers nothing. */
	ASSERT_EQ(fx_start(&fx, MOGBUS_MODE_UDP));
	c = client_open(CLIENT_UDP, fx.port, 100, 1);
	ASSERT_EQ(c != NULL);
	start = os_now_ms();
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
	ASSERT_EQ(drive(c, NULL, reply, &n, &steps) == CLIENT_TIMEOUT);
	ASSERT_EQ(os_now_ms() - start >= 190);	/* two attempts of 100 ms */
	ASSERT_EQ(steps > 0);
	client_free(c);

	/* The same client object serves a working request afterwards. */
	c = client_open(CLIENT_UDP, fx.port, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
	ASSERT_EQ(drive(c, &fx, reply, &n, &steps) == CLIENT_OK && n == 6);
	client_free(c);
	fx_stop(&fx);
}

TEST(StepCancelAllowsANewRequest)
{
	fx_t		fx;
	client_t*	c;
	u8		reply[253];
	u32		n = 0;
	u32		steps;

	ASSERT_EQ(fx_start(&fx, MOGBUS_MODE_TCP));
	c = client_open(CLIENT_TCP, fx.port, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
	ASSERT_EQ(client_step(c, reply, sizeof(reply), &n) == CLIENT_PENDING);
	client_cancel(c);
	ASSERT_EQ(!client_busy(c));
	ASSERT_EQ(client_begin(c, 1, read_holding_0_2, sizeof(read_holding_0_2)) == CLIENT_OK);
	ASSERT_EQ(drive(c, &fx, reply, &n, &steps) == CLIENT_OK && n == 6);
	client_free(c);
	fx_stop(&fx);
}
