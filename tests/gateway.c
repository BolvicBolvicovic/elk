/* Gateway devices: every request a device receives is forwarded to a remote (here a second library
 * server on its own thread, the "real PLC") and the reply goes back, over the tcp mode. */
#define _GNU_SOURCE
#include "vtest.h"
#include "mogbus.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <unistd.h>

typedef struct svc_t svc_t;

/** @brief A context with one server stepped on its own thread. */
struct svc_t
{
	mogbus_t*		ctx;
	mogbus_server_t*	server;
	mogbus_device_t*	dev;
	u16			port;
	pthread_t		thread;
	bool			running;
	atomic_bool		stop;
};

static void*
svc_thread(void* arg)
{
	svc_t* s = arg;

	while (!atomic_load(&s->stop))
		(void)mogbus_server_step(s->server, 200);
	return NULL;
}

/* Safe to call twice and on a service that never started. */
static void
svc_stop(void* arg)
{
	svc_t* s = arg;

	if (s->running)
	{
		atomic_store(&s->stop, true);
		pthread_join(s->thread, NULL);
	}
	if (s->server)
		mogbus_server_close(s->server);
	if (s->ctx)
		mogbus_destroy(s->ctx);
	memset(s, 0, sizeof(*s));
}

static bool
add_point(mogbus_device_t* dev, mogbus_space_t space, uint32_t address, double value)
{
	mogbus_point_t p = { .space = space, .address = address,
			     .type = space == MOGBUS_COIL || space == MOGBUS_DISCRETE ? MOGBUS_TYPE_BOOL : MOGBUS_TYPE_U16,
			     .value = value };

	return mogbus_device_add_point(dev, &p) == MOGBUS_OK;
}

static int
custom_fc(void* user, mogbus_device_t* dev, uint8_t unit, uint8_t code, const uint8_t* data, size_t len,
	  uint8_t* reply, size_t cap, size_t* reply_len)
{
	(void)user; (void)dev; (void)code; (void)cap;
	reply[0]   = unit;
	reply[1]   = len ? data[0] : 0;
	*reply_len = 2;
	return 0;
}

/* The PLC: unit 1, holding 3 = 77, holding 5 = 0, coil 4 = off, user-defined function code 0x41 (replies
 * unit, first byte). `serve` false: the server accepts connections (the kernel does) and never answers. */
static bool
plc_start(svc_t* s, bool serve)
{
	mogbus_server_options_t	o = mogbus_server_options_defaults();

	memset(s, 0, sizeof(*s));
	s->port = ts_free_port();
	mogbus_create(&s->ctx);
	if (!s->ctx || !s->port)
		return false;
	mogbus_add_device(s->ctx, 1, "plc", &s->dev);
	if (!s->dev ||
	    !add_point(s->dev, MOGBUS_HOLDING, 3, 77) ||
	    !add_point(s->dev, MOGBUS_HOLDING, 5, 0) ||
	    !add_point(s->dev, MOGBUS_COIL, 4, 0) ||
	    mogbus_device_add_function_code(s->dev, 0x41, custom_fc, NULL) != MOGBUS_OK)
		return false;
	o.port = s->port;
	mogbus_server_create(s->ctx, &o, &s->server);
	if (!s->server)
		return false;
	if (serve)
		s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return !serve || s->running;
}

/* The gateway: device `unit` forwarding to the PLC on `plc_port` as `upstream_unit`, served in `mode`. */
static bool
gw_start(svc_t* s, u16 plc_port, u32 timeout_ms, uint8_t unit, uint8_t upstream_unit, mogbus_mode_t mode)
{
	mogbus_server_options_t	o  = mogbus_server_options_defaults();
	mogbus_client_options_t	co = mogbus_client_options_defaults();

	memset(s, 0, sizeof(*s));
	s->port = ts_free_port();
	mogbus_create(&s->ctx);
	if (!s->ctx || !s->port)
		return false;
	co.port       = plc_port;
	co.timeout_ms = timeout_ms;
	mogbus_context_add_remote(s->ctx, "plc", &co, 1);
	mogbus_add_device(s->ctx, unit, "gw", &s->dev);
	if (!s->dev ||
	    mogbus_device_set_gateway(s->dev, "plc", upstream_unit) != MOGBUS_OK)
		return false;
	o.mode = mode;
	o.port = s->port;
	mogbus_server_create(s->ctx, &o, &s->server);
	if (!s->server)
		return false;
	s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return s->running;
}

static mogbus_client_t*
open_client(u16 port, mogbus_mode_t mode, u32 timeout_ms)
{
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c = NULL;

	o.mode       = mode;
	o.port       = port;
	o.timeout_ms = timeout_ms;
	mogbus_client_open(&o, &c);
	return c;
}

/* Reads one holding register; *exception is the exception code when the result is MOGBUS_ERR_EXCEPTION, else 0. */
static mogbus_result_t
read_holding(mogbus_client_t* c, uint8_t unit, uint16_t address, uint16_t* value, uint8_t* exception)
{
	mogbus_result_t rc = mogbus_client_read_holding_registers(c, unit, address, 1, value);

	*exception = rc == MOGBUS_ERR_EXCEPTION ? mogbus_client_last_exception(c) : 0;
	return rc;
}

TEST(GatewayForwardsReadsAndWrites)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	mogbus_client_t*	c;
	mogbus_client_t*	direct;
	uint16_t		v = 0;
	uint16_t		regs[2] = { 11, 22 };
	uint8_t			bit = 2;
	uint8_t			exc = 0;
	mogbus_remote_info_t	info;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, MOGBUS_MODE_TCP));
	c = open_client(gw.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	direct = open_client(plc.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(c != NULL && direct != NULL);

	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), MOGBUS_OK);
	ASSERT_EQ(v, 77);
	ASSERT_EQ(mogbus_client_write_register(c, 1, 5, 4321), MOGBUS_OK);
	ASSERT_EQ(mogbus_client_read_holding_registers(direct, 1, 5, 1, &v), MOGBUS_OK);
	ASSERT_EQ(v, 4321);
	ASSERT_EQ(mogbus_client_write_registers(c, 1, 5, 1, regs), MOGBUS_OK);
	ASSERT_EQ(mogbus_client_read_holding_registers(direct, 1, 5, 1, &v), MOGBUS_OK);
	ASSERT_EQ(v, 11);
	ASSERT_EQ(mogbus_client_write_coil(c, 1, 4, true), MOGBUS_OK);
	ASSERT_EQ(mogbus_client_read_coils(c, 1, 4, 1, &bit), MOGBUS_OK);
	ASSERT_EQ(bit, 1);
	ASSERT_EQ(mogbus_remote_info(gw.ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.sent, 5);
	ASSERT_EQ(info.replied, 5);
	ASSERT_EQ(info.failed, 0);
}

TEST(GatewayForwardsOtherFunctionCodesAndExceptions)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	mogbus_client_t*	c;
	uint8_t			query[4] = { 0x00, 0x00, 0xAB, 0xCD };
	uint8_t			data[2] = { 0x07, 0x00 };
	uint8_t			reply[16];
	mogbus_request_t	req = { .unit = 1, .function_code = 8, .data = query, .data_len = 4,
					.reply = reply, .reply_cap = sizeof(reply) };
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, MOGBUS_MODE_TCP));
	c = open_client(gw.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);

	/* Diagnostics, subfunction 0: the PLC echoes the query. */
	ASSERT_EQ(mogbus_client_request(c, &req), MOGBUS_OK);
	ASSERT_EQ(req.reply_len, 4);
	ASSERT_EQ(reply, query, 4);
	/* A user-defined code only the PLC knows (the gateway device has none). */
	req = (mogbus_request_t){ .unit = 1, .function_code = 0x41, .data = data, .data_len = 2,
				  .reply = reply, .reply_cap = sizeof(reply) };
	ASSERT_EQ(mogbus_client_request(c, &req), MOGBUS_OK);
	ASSERT_EQ(req.reply_len, 2);
	ASSERT_EQ(reply[0], 1);
	ASSERT_EQ(reply[1], 7);
	/* The PLC's exceptions pass through unchanged; the connection stays usable. */
	ASSERT_EQ(read_holding(c, 1, 99, &v, &exc), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(exc, 2);
	req = (mogbus_request_t){ .unit = 1, .function_code = 0x42, .reply = reply, .reply_cap = sizeof(reply) };
	ASSERT_EQ(mogbus_client_request(c, &req), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(mogbus_client_last_exception(c), 1);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), MOGBUS_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayUnitSentUpstream)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	svc_t			gw_fixed = { 0 };
	mogbus_client_t*	c;
	mogbus_client_t*	fixed;
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	DEFER(svc_stop, &gw_fixed);
	ASSERT_EQ(plc_start(&plc, true));
	/* Unit 0: the request's own unit goes upstream; the PLC has no unit 5 (gateway target failed, 0x0B). */
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 5, 0, MOGBUS_MODE_TCP));
	/* An explicit unit replaces it. */
	ASSERT_EQ(gw_start(&gw_fixed, plc.port, 1000, 5, 1, MOGBUS_MODE_TCP));
	c     = open_client(gw.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	fixed = open_client(gw_fixed.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &fixed);
	ASSERT_EQ(c != NULL && fixed != NULL);

	ASSERT_EQ(read_holding(c, 5, 3, &v, &exc), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(exc, 0x0B);
	ASSERT_EQ(read_holding(fixed, 5, 3, &v, &exc), MOGBUS_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayAnswersGatewayExceptionsWhenTheRemoteFails)
{
	svc_t			silent = { 0 };
	svc_t			gw_slow = { 0 };
	svc_t			gw_down = { 0 };
	mogbus_client_t*	slow;
	mogbus_client_t*	down;
	uint16_t		v = 0;
	uint8_t			exc = 0;
	u64			start;

	DEFER(svc_stop, &silent);
	DEFER(svc_stop, &gw_slow);
	DEFER(svc_stop, &gw_down);
	ASSERT_EQ(plc_start(&silent, false));	/* accepts, never answers */
	ASSERT_EQ(gw_start(&gw_slow, silent.port, 200, 1, 0, MOGBUS_MODE_TCP));
	ASSERT_EQ(gw_start(&gw_down, ts_refused_port(), 200, 1, 0, MOGBUS_MODE_TCP));	/* nothing listens */
	slow = open_client(gw_slow.port, MOGBUS_MODE_TCP, 3000);
	DEFER(ts_defer_client_close, &slow);
	down = open_client(gw_down.port, MOGBUS_MODE_TCP, 3000);
	DEFER(ts_defer_client_close, &down);
	ASSERT_EQ(slow != NULL && down != NULL);

	start = os_now_ms();
	ASSERT_EQ(read_holding(slow, 1, 3, &v, &exc), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(exc, 0x0B);
	ASSERT_EQ(os_now_ms() - start >= 150);
	ASSERT_EQ(read_holding(down, 1, 3, &v, &exc), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(exc, 0x0A);
}

TEST(GatewayAnswersServerBusyWhenTheRemoteQueueIsFull)
{
	svc_t			silent = { 0 };
	svc_t			gw = { 0 };
	mogbus_client_t*	c;
	mogbus_remote_info_t	info;
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &silent);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&silent, false));
	ASSERT_EQ(gw_start(&gw, silent.port, 30000, 1, 0, MOGBUS_MODE_TCP));
	/* One request in flight and 16 queued behind it fill the remote. */
	for (uint32_t i = 0; i < 17; i++)
		ASSERT_EQ(mogbus_remote_write(gw.ctx, "plc", 0, MOGBUS_HOLDING, 3, (uint16_t)i), MOGBUS_OK);
	c = open_client(gw.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(exc, 6);
	ASSERT_EQ(mogbus_remote_info(gw.ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.dropped, 1);
}

TEST(GatewayRepliesGetTheFaultsOfTheGatewayDevice)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	mogbus_client_t*	c;
	mogbus_client_t*	direct;
	mogbus_fault_t		delay = { .percent = 100, .delay_ms = 250 };
	mogbus_fault_t		error = { .percent = 100, .code = 4 };
	uint16_t		v = 0;
	uint8_t			exc = 0;
	u64			start;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, MOGBUS_MODE_TCP));
	c = open_client(gw.port, MOGBUS_MODE_TCP, 3000);
	DEFER(ts_defer_client_close, &c);
	direct = open_client(plc.port, MOGBUS_MODE_TCP, 2000);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(c != NULL && direct != NULL);

	ASSERT_EQ(mogbus_device_set_fault(gw.dev, MOGBUS_FAULT_DELAY, &delay), MOGBUS_OK);
	start = os_now_ms();
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), MOGBUS_OK);
	ASSERT_EQ(v, 77);
	ASSERT_EQ(os_now_ms() - start >= 240);
	ASSERT_EQ(mogbus_device_clear_fault(gw.dev, MOGBUS_FAULT_DELAY), MOGBUS_OK);

	/* The exception replaces the reply, the request still reached the PLC. */
	ASSERT_EQ(mogbus_device_set_fault(gw.dev, MOGBUS_FAULT_EXCEPTION, &error), MOGBUS_OK);
	ASSERT_EQ(mogbus_client_write_register(c, 1, 5, 9), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(mogbus_client_last_exception(c), 4);
	ASSERT_EQ(mogbus_client_read_holding_registers(direct, 1, 5, 1, &v), MOGBUS_OK);
	ASSERT_EQ(v, 9);
}

TEST(GatewayCancelsAForwardWhenTheClientLeaves)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	mogbus_client_t*	impatient;
	mogbus_client_t*	c;
	mogbus_fault_t		slow = { .percent = 100, .delay_ms = 300 };
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(mogbus_device_set_fault(plc.dev, MOGBUS_FAULT_DELAY, &slow), MOGBUS_OK);
	ASSERT_EQ(gw_start(&gw, plc.port, 2000, 1, 0, MOGBUS_MODE_TCP));
	impatient = open_client(gw.port, MOGBUS_MODE_TCP, 50);
	ASSERT_EQ(impatient != NULL);
	/* Gives up while the PLC is still thinking, and goes away. */
	ASSERT_EQ(read_holding(impatient, 1, 3, &v, &exc), MOGBUS_ERR_TIMEOUT);
	mogbus_client_close(impatient);

	c = open_client(gw.port, MOGBUS_MODE_TCP, 3000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), MOGBUS_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayOnOtherTransportsAnswersGatewayPathUnavailable)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	mogbus_client_t*	c;
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, MOGBUS_MODE_UDP));
	c = open_client(gw.port, MOGBUS_MODE_UDP, 2000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), MOGBUS_ERR_EXCEPTION);
	ASSERT_EQ(exc, 0x0A);
}

TEST(GatewaySetupRules)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = NULL;
	mogbus_device_t*	plain = NULL;
	mogbus_client_options_t	co = mogbus_client_options_defaults();
	mogbus_device_info_t	info;
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 1, .type = MOGBUS_TYPE_U16 };

	ASSERT_EQ(mogbus_create(&ctx), MOGBUS_OK);
	DEFER(ts_defer_destroy, &ctx);
	co.port = 1;
	ASSERT_EQ(mogbus_context_add_remote(ctx, "plc", &co, 1), MOGBUS_OK);
	ASSERT_EQ(mogbus_add_device(ctx, 1, "gw", &dev), MOGBUS_OK);
	ASSERT_EQ(mogbus_add_device(ctx, 2, "plain", &plain), MOGBUS_OK);

	ASSERT_EQ(mogbus_device_info(dev, &info));
	ASSERT_EQ(info.gateway == NULL);
	ASSERT_EQ(mogbus_device_set_gateway(dev, "nope", 0), MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "nope") != NULL);
	ASSERT_EQ(mogbus_device_set_gateway(NULL, "plc", 0), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_add_point(plain, &p), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_set_gateway(plain, "plc", 0), MOGBUS_ERR_INVALID);	/* has a point */
	ASSERT_EQ(mogbus_device_info(plain, &info));
	ASSERT_EQ(info.gateway == NULL);

	ASSERT_EQ(mogbus_device_set_gateway(dev, "plc", 9), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_info(dev, &info));
	ASSERT_EQ(info.gateway, "plc");
	ASSERT_EQ(info.gateway_unit, 9);
	ASSERT_EQ(mogbus_device_add_point(dev, &p), MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "gateway") != NULL);
	ASSERT_EQ(mogbus_device_add_function_code(dev, 0x41, custom_fc, NULL), MOGBUS_ERR_INVALID);

	ASSERT_EQ(mogbus_device_set_gateway(dev, NULL, 0), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_info(dev, &info));
	ASSERT_EQ(info.gateway == NULL);
	ASSERT_EQ(info.gateway_unit, 0);
	ASSERT_EQ(mogbus_device_add_point(dev, &p), MOGBUS_OK);
}
