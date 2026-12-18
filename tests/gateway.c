/* Gateway devices: every request a device receives is forwarded to a remote (here a second library
 * endpoint on its own thread, the "real PLC") and the reply goes back, over the tcp mode. */
#define _GNU_SOURCE
#include "vtest.h"
#include "elk.h"
#include "modbus/ascii.h"
#include "modbus/rtu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include "vlib/macros.h"
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <sys/socket.h>
#include <string.h>
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

typedef struct svc_t svc_t;

/** @brief A context with one endpoint stepped on its own thread. */
struct svc_t
{
	elk_t*		ctx;
	const char*	endpoint;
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
		(void)elk_step(s->ctx, 200);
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
	if (s->endpoint)
		elk_remove_endpoint(s->ctx, s->endpoint);
	if (s->ctx)
		elk_destroy(s->ctx);
	memset(s, 0, sizeof(*s));
}

static bool
add_point(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double value)
{
	elk_point_t p = { .name = ts_point_name(space, address), .ids[0] = ELK_MODBUS_POINT(space, address),
			     .type = space == ELK_MODBUS_COIL || space == ELK_MODBUS_DISCRETE ? ELK_TYPE_BOOL : ELK_TYPE_U16 };

	if (p.type == ELK_TYPE_BOOL)
		p.value.as_bool = value != 0;
	else
		p.value.as_u16 = (uint16_t)value;
	return elk_device_add_point(ctx, device, &p) == ELK_OK;
}

static void
custom_fc(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	(void)user; (void)ctx; (void)device;
	reply->data[0] = call->payload.modbus.unit_id;
	reply->data[1] = call->payload.modbus.size ? call->payload.modbus.data[0] : 0;
	reply->size     = 2;
}

/* The PLC: unit 1, holding 3 = 77, holding 5 = 0, coil 4 = off, user-defined function code 0x41 (replies
 * unit, first byte). `serve` false: the endpoint accepts connections (the kernel does) and never answers. */
static bool
plc_start(svc_t* s, bool serve)
{
	elk_endpoint_options_t	o = { 0 };

	memset(s, 0, sizeof(*s));
	s->port = ts_free_port();
	if (!s->port)
		return false;
	{
		static const char* const	endpoints[] = { "ep" };
		const elk_point_t		points[] = {
			ts_point(ELK_MODBUS_HOLDING, 3, 77), ts_point(ELK_MODBUS_HOLDING, 5, 0), ts_point(ELK_MODBUS_COIL, 4, 0),
		};
		const elk_function_t		functions[] = { { .name = "custom", .id.modbus = 0x41, .fn = custom_fc } };
		const elk_device_options_t	devices[] = { {
			.name = "plc", .ids = { ELK_MODBUS_UNIT(1) },
			.points = points, .point_count = 3, .functions = functions, .function_count = 1,
			.endpoints = endpoints, .endpoint_count = 1,
		} };

		o.name = "ep";
		o.port = s->port;
		if (elk_build(&(elk_options_t){ .devices = devices, .device_count = 1, .endpoints = &o, .endpoint_count = 1 }, &s->ctx) != ELK_OK)
			return false;
		s->endpoint = ts_last_endpoint(s->ctx);
	}
	if (serve)
		s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return !serve || s->running;
}

/* The gateway: device `unit` forwarding to the PLC on `plc_port` as `upstream_unit`, served in `mode`
 * (on `fd` for the fd modes, else on a free port). */
static bool
gw_start_on(svc_t* s, u16 plc_port, u32 timeout_ms, uint8_t unit, uint8_t upstream_unit, elk_transport_t mode,
	    int fd)
{
	elk_endpoint_options_t	o  = { 0 };
	elk_client_options_t	co = { 0 };

	memset(s, 0, sizeof(*s));
	s->port = ts_free_port();
	if (!s->port)
		return false;
	co.port       = plc_port;
	co.timeout_ms = timeout_ms;
	{
		static const char* const	endpoints[] = { "ep" };
		const elk_device_options_t	devices[] = { {
			.name = "gw", .ids = { ELK_MODBUS_UNIT(unit) },
			.modbus.gateway = { .remote = "plc", .unit = upstream_unit },
			.endpoints = endpoints, .endpoint_count = 1,
		} };
		const elk_remote_options_t	remotes[] = { { .name = "plc", .options = co, .device = ELK_MODBUS_UNIT(1) } };

		o.name   = "ep";
		o.transport = mode;
		o.port = s->port;
		o.fd   = fd;
		if (elk_build(&(elk_options_t){ .devices = devices, .device_count = 1, .remotes = remotes, .remote_count = 1,
					       .endpoints = &o, .endpoint_count = 1 }, &s->ctx) != ELK_OK)
			return false;
		s->endpoint = ts_last_endpoint(s->ctx);
	}
	s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return s->running;
}

static bool
gw_start(svc_t* s, u16 plc_port, u32 timeout_ms, uint8_t unit, uint8_t upstream_unit, elk_transport_t mode)
{
	return gw_start_on(s, plc_port, timeout_ms, unit, upstream_unit, mode, -1);
}

static elk_client_t*
open_client(u16 port, elk_transport_t mode, u32 timeout_ms)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*	c = NULL;

	o.transport       = mode;
	o.port       = port;
	o.timeout_ms = timeout_ms;
	elk_client_open(&o, &c);
	return c;
}

/* Reads one holding register; *exception is the exception code when the result is ELK_ERR_MODBUS_EXCEPTION, else 0. */
static elk_result_t
read_holding(elk_client_t* c, uint8_t unit, uint16_t address, uint16_t* value, uint8_t* exception)
{
	elk_result_t rc = ts_read_holding_registers(c, unit, address, 1, value);

	*exception = rc == ELK_ERR_MODBUS_EXCEPTION ? elk_modbus_last_exception(c) : 0;
	return rc;
}

TEST(GatewayForwardsReadsAndWrites)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	elk_client_t*	c;
	elk_client_t*	direct;
	uint16_t		v = 0;
	uint16_t		regs[2] = { 11, 22 };
	uint8_t			bit = 2;
	uint8_t			exc = 0;
	elk_remote_info_t	info;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, ELK_TRANSPORT_TCP));
	c = open_client(gw.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	direct = open_client(plc.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(c != NULL && direct != NULL);

	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
	ASSERT_EQ(v, 77);
	ASSERT_EQ(ts_write_register(c, 1, 5, 4321), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(direct, 1, 5, 1, &v), ELK_OK);
	ASSERT_EQ(v, 4321);
	ASSERT_EQ(ts_write_registers(c, 1, 5, 1, regs), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(direct, 1, 5, 1, &v), ELK_OK);
	ASSERT_EQ(v, 11);
	ASSERT_EQ(ts_write_coil(c, 1, 4, true), ELK_OK);
	ASSERT_EQ(ts_read_coils(c, 1, 4, 1, &bit), ELK_OK);
	ASSERT_EQ(bit, 1);
	ASSERT_EQ(elk_remote_info(gw.ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.sent, 5);
	ASSERT_EQ(info.replied, 5);
	ASSERT_EQ(info.failed, 0);
}

/* Steps the whole context instead of one endpoint: its frame wait serves the remote. */
static void*
context_thread(void* arg)
{
	svc_t* s = arg;

	while (!atomic_load(&s->stop))
		(void)elk_step(s->ctx, 200);
	return NULL;
}

TEST(GatewayForwardsThroughTheContextStep)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	elk_client_t*	c;
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, ELK_TRANSPORT_TCP));
	atomic_store(&gw.stop, true);
	pthread_join(gw.thread, NULL);
	atomic_store(&gw.stop, false);
	gw.running = pthread_create(&gw.thread, NULL, context_thread, &gw) == 0;
	ASSERT(gw.running);
	c = open_client(gw.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	ASSERT(c != NULL);

	for (u32 i = 0; i < 3; i++)
	{
		ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
		ASSERT_EQ(v, 77);
	}
}

TEST(GatewayForwardsOtherFunctionCodesAndExceptions)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	elk_client_t*	c;
	uint8_t			query[4] = { 0x00, 0x00, 0xAB, 0xCD };
	uint8_t			data[2] = { 0x07, 0x00 };
	uint8_t			reply[16];
	elk_modbus_request_t	req = { .unit = 1, .payload.raw.function_code = 8, .payload.raw.data = query, .payload.raw.data_size = 4,
					.payload.raw.reply = reply, .payload.raw.reply_capacity = sizeof(reply) };
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, ELK_TRANSPORT_TCP));
	c = open_client(gw.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);

	/* Diagnostics, subfunction 0: the PLC echoes the query. */
	ASSERT_EQ(elk_modbus_request(c, &req), ELK_OK);
	ASSERT_EQ(req.payload.raw.reply_size, 4);
	ASSERT_EQ(reply, query, 4);
	/* A user-defined code only the PLC knows (the gateway device has none). */
	req = (elk_modbus_request_t){ .unit = 1, .payload.raw.function_code = 0x41, .payload.raw.data = data, .payload.raw.data_size = 2,
				  .payload.raw.reply = reply, .payload.raw.reply_capacity = sizeof(reply) };
	ASSERT_EQ(elk_modbus_request(c, &req), ELK_OK);
	ASSERT_EQ(req.payload.raw.reply_size, 2);
	ASSERT_EQ(reply[0], 1);
	ASSERT_EQ(reply[1], 7);
	/* The PLC's exceptions pass through unchanged; the connection stays usable. */
	ASSERT_EQ(read_holding(c, 1, 99, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(exc, 2);
	req = (elk_modbus_request_t){ .unit = 1, .payload.raw.function_code = 0x42, .payload.raw.reply = reply, .payload.raw.reply_capacity = sizeof(reply) };
	ASSERT_EQ(elk_modbus_request(c, &req), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 1);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayUnitSentUpstream)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	svc_t			gw_fixed = { 0 };
	elk_client_t*	c;
	elk_client_t*	fixed;
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	DEFER(svc_stop, &gw_fixed);
	ASSERT_EQ(plc_start(&plc, true));
	/* Unit 0: the request's own unit goes upstream; the PLC has no unit 5 (gateway target failed, 0x0B). */
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 5, 0, ELK_TRANSPORT_TCP));
	/* An explicit unit replaces it. */
	ASSERT_EQ(gw_start(&gw_fixed, plc.port, 1000, 5, 1, ELK_TRANSPORT_TCP));
	c     = open_client(gw.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	fixed = open_client(gw_fixed.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &fixed);
	ASSERT_EQ(c != NULL && fixed != NULL);

	ASSERT_EQ(read_holding(c, 5, 3, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(exc, 0x0B);
	ASSERT_EQ(read_holding(fixed, 5, 3, &v, &exc), ELK_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayAnswersGatewayExceptionsWhenTheRemoteFails)
{
	svc_t			silent = { 0 };
	svc_t			gw_slow = { 0 };
	svc_t			gw_down = { 0 };
	elk_client_t*	slow;
	elk_client_t*	down;
	uint16_t		v = 0;
	uint8_t			exc = 0;
	u64			start;

	DEFER(svc_stop, &silent);
	DEFER(svc_stop, &gw_slow);
	DEFER(svc_stop, &gw_down);
	ASSERT_EQ(plc_start(&silent, false));	/* accepts, never answers */
	ASSERT_EQ(gw_start(&gw_slow, silent.port, 200, 1, 0, ELK_TRANSPORT_TCP));
	ASSERT_EQ(gw_start(&gw_down, ts_refused_port(), 200, 1, 0, ELK_TRANSPORT_TCP));	/* nothing listens */
	slow = open_client(gw_slow.port, ELK_TRANSPORT_TCP, 3000);
	DEFER(ts_defer_client_close, &slow);
	down = open_client(gw_down.port, ELK_TRANSPORT_TCP, 3000);
	DEFER(ts_defer_client_close, &down);
	ASSERT_EQ(slow != NULL && down != NULL);

	start = os_now_ms();
	ASSERT_EQ(read_holding(slow, 1, 3, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(exc, 0x0B);
	ASSERT_EQ(os_now_ms() - start >= 150);
	ASSERT_EQ(read_holding(down, 1, 3, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(exc, 0x0A);
}

TEST(GatewayAnswersServerBusyWhenTheRemoteQueueIsFull)
{
	svc_t			silent = { 0 };
	svc_t			gw = { 0 };
	elk_client_t*	c;
	elk_remote_info_t	info;
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &silent);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&silent, false));
	ASSERT_EQ(gw_start(&gw, silent.port, 30000, 1, 0, ELK_TRANSPORT_TCP));
	/* One request in flight and 16 queued behind it fill the remote. */
	for (uint32_t i = 0; i < 17; i++)
		ASSERT_EQ(ts_remote_write16(gw.ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, (uint16_t)i), ELK_OK);
	c = open_client(gw.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(exc, 6);
	ASSERT_EQ(elk_remote_info(gw.ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.dropped, 1);
}

TEST(GatewayRepliesGetTheFaultsOfTheGatewayDevice)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	elk_client_t*	c;
	elk_client_t*	direct;
	elk_fault_t		delay = { .percent = 100, .delay_ms = 250 };
	elk_fault_t		error = { .percent = 100, .modbus_exception = 4 };
	uint16_t		v = 0;
	uint8_t			exc = 0;
	u64			start;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, ELK_TRANSPORT_TCP));
	c = open_client(gw.port, ELK_TRANSPORT_TCP, 3000);
	DEFER(ts_defer_client_close, &c);
	direct = open_client(plc.port, ELK_TRANSPORT_TCP, 2000);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(c != NULL && direct != NULL);

	delay.kind = ELK_FAULT_DELAY;
	ASSERT_EQ(elk_set_fault(gw.ctx, TS_DEVICE("gw"), &delay), ELK_OK);
	start = os_now_ms();
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
	ASSERT_EQ(v, 77);
	ASSERT_EQ(os_now_ms() - start >= 240);
	ASSERT_EQ(elk_clear_fault(gw.ctx, TS_DEVICE("gw"), ELK_FAULT_DELAY), ELK_OK);

	/* The exception replaces the reply, the request still reached the PLC. */
	error.kind = ELK_FAULT_ERROR;
	ASSERT_EQ(elk_set_fault(gw.ctx, TS_DEVICE("gw"), &error), ELK_OK);
	ASSERT_EQ(ts_write_register(c, 1, 5, 9), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 4);
	ASSERT_EQ(ts_read_holding_registers(direct, 1, 5, 1, &v), ELK_OK);
	ASSERT_EQ(v, 9);
}

TEST(GatewayCancelsAForwardWhenTheClientLeaves)
{
	svc_t			plc = { 0 };
	svc_t			gw  = { 0 };
	elk_client_t*	impatient;
	elk_client_t*	c;
	elk_fault_t		slow = { .percent = 100, .delay_ms = 300 };
	uint16_t		v = 0;
	uint8_t			exc = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	ASSERT_EQ(plc_start(&plc, true));
	slow.kind = ELK_FAULT_DELAY;
	ASSERT_EQ(elk_set_fault(plc.ctx, TS_DEVICE("plc"), &slow), ELK_OK);
	ASSERT_EQ(gw_start(&gw, plc.port, 2000, 1, 0, ELK_TRANSPORT_TCP));
	impatient = open_client(gw.port, ELK_TRANSPORT_TCP, 50);
	ASSERT_EQ(impatient != NULL);
	/* Gives up while the PLC is still thinking, and goes away. */
	ASSERT_EQ(read_holding(impatient, 1, 3, &v, &exc), ELK_ERR_TIMEOUT);
	elk_client_close(impatient);

	c = open_client(gw.port, ELK_TRANSPORT_TCP, 3000);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayForwardsOnEveryNetworkTransport)
{
	static const elk_transport_t modes[] = {
		ELK_TRANSPORT_UDP, ELK_TRANSPORT_RTU_UDP, ELK_TRANSPORT_ASCII_UDP, ELK_TRANSPORT_RTU_TCP, ELK_TRANSPORT_ASCII_TCP,
	};

	for (u32 i = 0; i < ARRAY_COUNT(modes); i++)
	{
		svc_t			plc = { 0 };
		svc_t			gw  = { 0 };
		elk_client_t*	c   = NULL;
		uint16_t		v   = 0;
		uint8_t			exc = 0;

		DEFER(svc_stop, &plc);
		DEFER(svc_stop, &gw);
		DEFER(ts_defer_client_close, &c);
		ASSERT_EQ(plc_start(&plc, true));
		ASSERT_EQ(gw_start(&gw, plc.port, 1000, 1, 0, modes[i]));
		c = open_client(gw.port, modes[i], 2000);
		ASSERT_MSG(c != NULL, "mode %u", (unsigned)modes[i]);

		ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
		ASSERT_EQ(v, 77);
		ASSERT_EQ(ts_write_register(c, 1, 5, 4321), ELK_OK);
		ASSERT_EQ(read_holding(c, 1, 5, &v, &exc), ELK_OK);
		ASSERT_EQ(v, 4321);
		/* The PLC's own exception comes back as it is, and the next request still works. */
		ASSERT_EQ(read_holding(c, 1, 99, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(exc, 0x02);
		ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_OK);
	}
}

TEST(GatewayOnNetworkTransportsAnswersGatewayTargetFailedToRespond)
{
	static const elk_transport_t modes[] = {
		ELK_TRANSPORT_UDP, ELK_TRANSPORT_RTU_TCP, ELK_TRANSPORT_ASCII_TCP,
	};

	for (u32 i = 0; i < ARRAY_COUNT(modes); i++)
	{
		svc_t			plc = { 0 };
		svc_t			gw  = { 0 };
		elk_client_t*	c   = NULL;
		uint16_t		v   = 0;
		uint8_t			exc = 0;

		DEFER(svc_stop, &plc);
		DEFER(svc_stop, &gw);
		DEFER(ts_defer_client_close, &c);
		ASSERT_EQ(plc_start(&plc, false));
		ASSERT_EQ(gw_start(&gw, plc.port, 100, 1, 0, modes[i]));
		c = open_client(gw.port, modes[i], 3000);
		ASSERT_EQ(c != NULL);
		ASSERT_EQ(read_holding(c, 1, 3, &v, &exc), ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(exc, 0x0B);
	}
}

TEST(GatewayUdpAnswersServerBusyWhenAllSlotsAreInUse)
{
	enum { REQUESTS = 12 };
	svc_t		plc  = { 0 };
	svc_t		gw   = { 0 };
	elk_fault_t	slow = { .percent = 100, .delay_ms = 400 };
	int		fd   = -1;
	u32		ok   = 0;
	u32		busy = 0;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &gw);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(plc_start(&plc, true));
	slow.kind = ELK_FAULT_DELAY;
	ASSERT_EQ(elk_set_fault(plc.ctx, TS_DEVICE("plc"), &slow), ELK_OK);
	ASSERT_EQ(gw_start(&gw, plc.port, 3000, 1, 0, ELK_TRANSPORT_UDP));
	fd = ts_udp_loopback(gw.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0);

	/* The PLC answers none of them for 400 ms, so they all stay upstream. */
	for (u16 tid = 1; tid <= REQUESTS; tid++)
	{
		u8 req[12] = { (u8)(tid >> 8), (u8)tid, 0, 0, 0, 6, 1, 0x03, 0, 3, 0, 1 };

		ASSERT_EQ(send(fd, req, sizeof(req), 0), (ssize_t)sizeof(req));
	}
	for (u32 i = 0; i < REQUESTS; i++)
	{
		u8	buf[64];
		s32	got = ts_udp_recv(fd, buf, sizeof(buf), 3000);

		ASSERT_EQ(got >= 9);
		if (buf[7] == 0x03)
			ok++;
		else
		{
			ASSERT_EQ(buf[7], 0x83);
			ASSERT_EQ(buf[8], 0x06);
			busy++;
		}
	}
	ASSERT_EQ(ok, 8);
	ASSERT_EQ(busy, REQUESTS - 8);
}

#ifndef _WIN32
/* The frame (RTU or ASCII) of a request on the line. */
static u32
line_frame(bool ascii, uint8_t unit, const u8* pdu, u32 pdu_len, u8* frame)
{
	return ascii ? modbus_ascii_encode(frame, unit, pdu, pdu_len) : modbus_rtu_encode(frame, unit, pdu, pdu_len);
}

/* Waits for the first byte of a reply (`wait_ms`), then until the line is quiet, and returns the length of its
 * PDU (0 when nothing came). */
static u32
line_reply(int fd, bool ascii, uint8_t unit, u8* reply, u32 wait_ms)
{
	u8	in[MODBUS_ASCII_MAX_FRAME];
	u32	in_len  = 0;
	u32	timeout = wait_ms;

	for (;;)
	{
		struct pollfd	pfd = { .fd = fd, .events = POLLIN };
		ssize_t		got;

		if (poll(&pfd, 1, (int)timeout) <= 0)
			break;
		got = read(fd, in + in_len, sizeof(in) - in_len);
		if (got <= 0)
			break;
		in_len += (u32)got;
		timeout = 80;
	}
	if (in_len == 0)
		return 0;
	{
		u8		decoded[MODBUS_MAX_PDU + 2];
		u8		addr    = 0;
		const u8*	out     = NULL;
		u32		out_size = 0;
		bool		ok      = ascii ? modbus_ascii_decode(in, in_len, decoded, &addr, &out, &out_size) :
						  modbus_rtu_decode(in, in_len, &addr, &out, &out_size);

		ASSERT_MSG(ok && addr == unit, "bad reply frame (%u bytes)", in_len);
		memcpy(reply, out, out_size);
		return out_size;
	}
}

TEST(GatewayForwardsOnSerialLinesAndIgnoresFramesWhileWaiting)
{
	static const elk_transport_t modes[] = { ELK_TRANSPORT_RTU_FD, ELK_TRANSPORT_ASCII_FD };

	for (u32 i = 0; i < ARRAY_COUNT(modes); i++)
	{
		svc_t		plc    = { 0 };
		svc_t		gw     = { 0 };
		elk_fault_t	slow   = { .percent = 100, .delay_ms = 300 };
		int		fds[2] = { -1, -1 };
		bool		ascii  = modes[i] == ELK_TRANSPORT_ASCII_FD;
		u8		read3[5] = { 0x03, 0x00, 0x03, 0x00, 0x01 };
		u8		read5[5] = { 0x03, 0x00, 0x05, 0x00, 0x01 };
		u8		frame[MODBUS_ASCII_MAX_FRAME];
		u8		reply[MODBUS_MAX_PDU];
		u32		len;

		DEFER(ts_defer_close_fd, &fds[0]);
		DEFER(ts_defer_close_fd, &fds[1]);
		DEFER(svc_stop, &plc);
		DEFER(svc_stop, &gw);
		ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, fds), 0);
		ASSERT_EQ(plc_start(&plc, true));
		ASSERT_EQ(gw_start_on(&gw, plc.port, 2000, 1, 0, modes[i], fds[1]));

		len = line_frame(ascii, 1, read3, sizeof(read3), frame);
		ASSERT_EQ(write(fds[0], frame, len), (ssize_t)len);
		ASSERT_EQ(line_reply(fds[0], ascii, 1, reply, 2000), 4);
		ASSERT_EQ(reply[0], 0x03);
		ASSERT_EQ(reply[3], 77);

		/* The PLC thinks for 300 ms: a frame sent meanwhile gets no answer and does not disturb the first. */
		slow.kind = ELK_FAULT_DELAY;
		ASSERT_EQ(elk_set_fault(plc.ctx, TS_DEVICE("plc"), &slow), ELK_OK);
		len = line_frame(ascii, 1, read5, sizeof(read5), frame);
		ASSERT_EQ(write(fds[0], frame, len), (ssize_t)len);
		usleep(120 * 1000);
		ASSERT_EQ(write(fds[0], frame, len), (ssize_t)len);
		ASSERT_EQ(line_reply(fds[0], ascii, 1, reply, 2000), 4);
		ASSERT_EQ(reply[0], 0x03);
		ASSERT_EQ(line_reply(fds[0], ascii, 1, reply, 700), 0);

		/* Back to normal afterwards. */
		len = line_frame(ascii, 1, read3, sizeof(read3), frame);
		ASSERT_EQ(write(fds[0], frame, len), (ssize_t)len);
		ASSERT_EQ(line_reply(fds[0], ascii, 1, reply, 2000), 4);
		ASSERT_EQ(reply[3], 77);
	}
}
#endif

TEST(GatewaySetupRules)
{
	elk_client_options_t	co = { 0 };
	elk_device_info_t	info;
	elk_point_t		p = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U16 };

	co.port = 1;
	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &co, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "gw", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "plain", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);

	ASSERT_EQ(elk_device_info(ts_ctx, "gw", &info), ELK_OK);
	ASSERT_EQ(info.modbus.gateway.remote == NULL);
	ASSERT_EQ(elk_modbus_device_set_gateway(ts_ctx, "gw", &(elk_modbus_gateway_t){ .remote = "nope", .unit = 0 }), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "nope") != NULL);
	ASSERT_EQ(elk_modbus_device_set_gateway(NULL, NULL, &(elk_modbus_gateway_t){ .remote = "plc", .unit = 0 }), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "plain", &p), ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_gateway(ts_ctx, "plain", &(elk_modbus_gateway_t){ .remote = "plc", .unit = 0 }), ELK_ERR_INVALID);	/* has a point */
	ASSERT_EQ(elk_device_info(ts_ctx, "plain", &info), ELK_OK);
	ASSERT_EQ(info.modbus.gateway.remote == NULL);

	ASSERT_EQ(elk_modbus_device_set_gateway(ts_ctx, "gw", &(elk_modbus_gateway_t){ .remote = "plc", .unit = 9 }), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "gw", &info), ELK_OK);
	ASSERT_EQ(info.modbus.gateway.remote, "plc");
	ASSERT_EQ(info.modbus.gateway.unit, 9);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "gw", &p), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "gateway") != NULL);
	ASSERT_EQ(elk_device_add_function(ts_ctx, "gw", &(elk_function_t){ .name = "custom", .id.modbus = 0x41, .fn = custom_fc }), ELK_ERR_INVALID);

	ASSERT_EQ(elk_modbus_device_set_gateway(ts_ctx, "gw", NULL), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "gw", &info), ELK_OK);
	ASSERT_EQ(info.modbus.gateway.remote == NULL);
	ASSERT_EQ(info.modbus.gateway.unit, 0);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "gw", &p), ELK_OK);
}
