/* Thread safety of the library: one context used by a serving thread, host threads and a client
 * at once, callbacks that call back into the context, and a stop from another thread. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

TS_CONTEXT_PER_TEST(ts_ctx)

enum
{
	HAMMER_ROUNDS = 20000,
	CLIENT_READS  = 300,
	REPLY_WAIT_MS = 3000,
	STOP_BOUND_MS = 1500,	/* the documented bound is one second */
	IDLE_CALLS    = 50,
	IDLE_CALL_MS  = 200,	/* a frame is 10 ms; a call waiting behind a sleeping frame took seconds */
	CUSTOM_FC     = 0x41,
};

typedef struct fx_t fx_t;
typedef struct hammer_t hammer_t;

struct fx_t
{
	elk_t*		ctx;
	const char*	device;
	const char*	endpoint;
	u16			port;
	pthread_t		thread;
	bool			serving;
	atomic_int		hook_calls;
	atomic_int		fc_calls;
};

struct hammer_t
{
	fx_t*		fx;
	uint32_t	address;
	bool		ok;
	pthread_t	thread;
};

/* The point on-read callback runs on the serving thread with the context locked and calls the
 * context again. */
static uint8_t
reentrant_read(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)point;
	fx_t*	fx    = user;
	double	value = 0;

	(void)access;
	atomic_fetch_add(&fx->hook_calls, 1);
	if (ts_get_number(ctx, device, ELK_MODBUS_HOLDING, 2, &value) != ELK_OK ||
	    ts_set_number(ctx, device, ELK_MODBUS_HOLDING, 2, value + 1) != ELK_OK)
		return 0;
	return 0;
}

static void
reentrant_fc(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	fx_t* fx = user;

	(void)call;
	atomic_fetch_add(&fx->fc_calls, 1);
	if (ts_set_number(ctx, device, ELK_MODBUS_HOLDING, 3, 7) != ELK_OK)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION;
		reply->modbus_exception = 4;
		return;
	}
	reply->data[0] = 0x2a;
	reply->size     = 1;
}

static void*
serve_thread(void* arg)
{
	fx_t* fx = arg;

	elk_run(fx->ctx);
	return NULL;
}

static void*
run_thread(void* arg)
{
	elk_run(arg);
	return NULL;
}

static void*
hammer_thread(void* arg)
{
	hammer_t* h = arg;

	h->ok = true;
	for (uint32_t i = 0; i < HAMMER_ROUNDS; i++)
	{
		double value = 0;

		if (ts_set_number(h->fx->ctx, h->fx->device, ELK_MODBUS_HOLDING, h->address, i % 60000) != ELK_OK ||
		    ts_get_number(h->fx->ctx, h->fx->device, ELK_MODBUS_HOLDING, h->address, &value) != ELK_OK ||
		    value != (double)(i % 60000))
			h->ok = false;
	}
	return NULL;
}

static bool
fx_start(fx_t* fx)
{
	elk_endpoint_t o = { 0 };

	memset(fx, 0, sizeof(*fx));
	fx->device = "threads";
	fx->port = ts_free_port();
	static const char* const	endpoints[] = { "ep" };
	elk_point_t			points[4];
	char				names[4][24];

	if (fx->port == 0)
		return false;
	ts_fill_u16_points(points, names, ELK_MODBUS_HOLDING, 4, 0);
	for (uint32_t i = 0; i < 4; i++)
		points[i].value.as_u16 = 0;
	o.name   = "ep";
	o.link.tcp.port = fx->port;
	if (elk_build(&(elk_options_t){ .devices = &(elk_device_t){ .name = "threads", .ids = { ELK_MODBUS_UNIT(1) },
							.points = points, .point_count = 4, .endpoints = endpoints, .endpoint_count = 1 },
				       .device_count = 1, .endpoints = &o, .endpoint_count = 1 }, &fx->ctx) != ELK_OK)
		return false;
	fx->endpoint = ts_last_endpoint(fx->ctx);
	fx->serving = pthread_create(&fx->thread, NULL, serve_thread, fx) == 0;
	return fx->serving;
}

/* Stops from this thread (not a signal); returns how long elk_run took to return. */
static u64
fx_stop(fx_t* fx)
{
	u64 start = os_now_ms();

	if (fx->serving)
	{
		(void)elk_stop_endpoint(fx->ctx, fx->endpoint);
		pthread_join(fx->thread, NULL);
		fx->serving = false;
	}
	start = os_now_ms() - start;
	if (fx->ctx)
		elk_destroy(fx->ctx);
	fx->ctx = NULL;
	return start;
}

/* DEFER callback: fx_stop() reports the time, a cleanup returns nothing. */
static void
fx_cleanup(void* fx)
{
	(void)fx_stop(fx);
}

static elk_client_t*
client_for(const fx_t* fx)
{
	elk_client_options_t o      = { 0 };
	elk_client_t*	client = NULL;

	o.link.tcp.port       = fx->port;
	o.timeout_ms = REPLY_WAIT_MS;
	elk_client_open(&o, &client);
	return client;
}

TEST(HostThreadsAndClientShareARunningServer)
{
	hammer_t		a = { .address = 0 };
	hammer_t		b = { .address = 1 };
	elk_client_t*	client;
	bool			reads_ok = true;
	fx_t			fixture = { 0 };

	DEFER(fx_cleanup, &fixture);
	ASSERT_EQ(fx_start(&fixture));
	a.fx = b.fx = &fixture;
	client = client_for(&fixture);
	ASSERT_EQ(client != NULL);
	DEFER(ts_defer_client_close, &client);
	ASSERT_EQ(pthread_create(&a.thread, NULL, hammer_thread, &a), 0);
	ASSERT_EQ(pthread_create(&b.thread, NULL, hammer_thread, &b), 0);
	for (u32 i = 0; i < CLIENT_READS; i++)
	{
		uint16_t regs[2] = { 0, 0 };

		if (ts_read_holding_registers(client, 1, 0, 2, regs) != ELK_OK ||
		    regs[0] >= 60000 ||
		    regs[1] >= 60000)
			reads_ok = false;
	}
	pthread_join(a.thread, NULL);
	pthread_join(b.thread, NULL);
	ASSERT_EQ(a.ok && b.ok);
	ASSERT_EQ(reads_ok);
	ASSERT_EQ(fx_stop(&fixture) < STOP_BOUND_MS);
}

TEST(CallbacksMayCallBackIntoTheContext)
{
	elk_client_t*	client;
	uint16_t		regs[1] = { 0 };
	uint8_t			reply[8];
	size_t			reply_size = 0;
	double			value = 0;
	fx_t			fixture = { 0 };

	DEFER(fx_cleanup, &fixture);
	ASSERT_EQ(fx_start(&fixture));
	ASSERT_EQ(ts_set_hook(fixture.ctx, fixture.device, ts_find_point(fixture.ctx, fixture.device, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, reentrant_read, &fixture), ELK_OK);
	ASSERT_EQ(elk_device_add_function(fixture.ctx, fixture.device, &(elk_function_t){ .name = "reentrant", .id.modbus = CUSTOM_FC, .fn = reentrant_fc, .user = &fixture }), ELK_OK);
	client = client_for(&fixture);
	ASSERT_EQ(client != NULL);
	DEFER(ts_defer_client_close, &client);
	ASSERT_EQ(ts_read_holding_registers(client, 1, 0, 1, regs), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(client, 1, 0, 1, regs), ELK_OK);
	ASSERT_EQ(atomic_load(&fixture.hook_calls), 2);
	ASSERT_EQ(ts_get_number(fixture.ctx, fixture.device, ELK_MODBUS_HOLDING, 2, &value) == ELK_OK && value == 2);
	{
		elk_modbus_request_t request = { .unit = 1, .payload.raw.function_code = CUSTOM_FC, .payload.raw.reply = reply, .payload.raw.reply_capacity = sizeof(reply) };

		ASSERT_EQ(elk_modbus_request(client, &request), ELK_OK);
		reply_size = request.payload.raw.reply_size;
	}
	ASSERT_EQ(reply_size == 1 && reply[0] == 0x2a && atomic_load(&fixture.fc_calls) == 1);
	ASSERT_EQ(fx_stop(&fixture) < STOP_BOUND_MS);
}

/* elk_run() with devices and no endpoint sleeps out each frame without the lock, so a host thread
 * gets in between frames. */
TEST(RunWithoutAnEndpointLetsHostThreadsIn)
{
	elk_point_t	p   = { .name = "p", .ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].space = ELK_MODBUS_HOLDING, .type = ELK_TYPE_U16 };
	pthread_t	thread;
	u64		worst = 0;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "idle", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "idle", &p), ELK_OK);
	ASSERT_EQ(pthread_create(&thread, NULL, run_thread, ts_ctx), 0);
	for (u32 i = 0; i < IDLE_CALLS; i++)
	{
		double	value = 0;
		u64	start;
		u64	took;

		/* Land the calls at random points of the frames, the run thread at work. */
		nanosleep(&(struct timespec){ .tv_nsec = 3000000 }, NULL);
		start = os_now_ms();

		ASSERT_EQ(ts_get_number(ts_ctx, "idle", ELK_MODBUS_HOLDING, 0, &value), ELK_OK);
		took  = os_now_ms() - start;
		worst = took > worst ? took : worst;
	}
	elk_stop(ts_ctx);
	pthread_join(thread, NULL);
	ASSERT_MSG(worst < IDLE_CALL_MS, "slowest call %llu ms", (unsigned long long)worst);
}

#if WITH_CONFIG
enum
{
	SLOW_READ_MS  = 20,
	SLOW_CLIENTS  = 8,
	TICK_RUN_MS   = 1500,
	TICK_SLACK_MS = 150,
};

typedef struct poller_t poller_t;

/* One client connection reading the slow point until the deadline. */
struct poller_t
{
	fx_t*		fx;
	u64		until_ms;
	bool		ok;
	pthread_t	thread;
};

/* An on-read callback that takes a while, so the later requests of a frame end well after it
 * started. */
static uint8_t
slow_read(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)point;
	(void)user; (void)ctx; (void)device; (void)access;
	nanosleep(&(struct timespec){ .tv_nsec = SLOW_READ_MS * 1000000L }, NULL);
	return 0;
}

static void*
poll_thread(void* arg)
{
	poller_t*	p      = arg;
	elk_client_t*	client = client_for(p->fx);

	p->ok = client != NULL;
	while (p->ok &&
	       os_now_ms() < p->until_ms)
	{
		uint16_t reg = 0;

		p->ok = ts_read_holding_registers(client, 1, 2, 1, &reg) == ELK_OK;
	}
	elk_client_close(client);
	return NULL;
}

/* With the terminal UI on, the view ticks the devices after the requests of a frame: at the
 * current time, never at the frame's start, so a machine summing (elapsed-ms) keeps real time
 * while several clients make each frame long. */
TEST(TuiTicksDevicesForwardOnly)
{
	fx_t			fx = { 0 };
	poller_t		pollers[SLOW_CLIENTS];
	elk_endpoint_t	o = { 0 };
	double			total = 0;
	u64			start;
	u64			wall;

	DEFER(fx_cleanup, &fx);
	fx.port = ts_free_port();
	start   = os_now_ms();
	ASSERT_EQ(ts_load_config(&fx.ctx, ELK_CONFIG_TEXT, "(device \"d\" (id (modbus 1))"
		"  (point \"total\" (id (modbus (holding 0))) (type u32) (static 0) (access read-only))"
		"  (point \"slow\" (id (modbus (holding 2))) (type u16) (static 0) (access read-only))"
		"  (machine clock (initial a) (var total 0)"
		"    (state a (on-tick (set! total (+ total (elapsed-ms))) (set! (holding 0) total)))))", NULL), ELK_OK);
	fx.device = "d";
	ASSERT_EQ(elk_device_add_endpoint(fx.ctx, fx.device, "ep"), ELK_OK);
	ASSERT_EQ(ts_set_hook(fx.ctx, fx.device, ts_find_point(fx.ctx, fx.device, ELK_MODBUS_HOLDING, 2), ELK_HOOK_BEFORE_READ, slow_read, NULL), ELK_OK);
	ASSERT_EQ(elk_set_tui(fx.ctx, 50), ELK_OK);
	o.name   = "ep";
	o.link.tcp.port = fx.port;
	ASSERT_EQ(ts_endpoint_create(fx.ctx, &o, &fx.endpoint), ELK_OK);
	ASSERT_EQ(pthread_create(&fx.thread, NULL, run_thread, fx.ctx), 0);
	fx.serving = true;
	for (u32 i = 0; i < SLOW_CLIENTS; i++)
	{
		pollers[i] = (poller_t){ .fx = &fx, .until_ms = start + TICK_RUN_MS };
		ASSERT_EQ(pthread_create(&pollers[i].thread, NULL, poll_thread, &pollers[i]), 0);
	}
	for (u32 i = 0; i < SLOW_CLIENTS; i++)
		pthread_join(pollers[i].thread, NULL);
	elk_stop(fx.ctx);
	pthread_join(fx.thread, NULL);
	fx.serving = false;
	wall = os_now_ms() - start;
	for (u32 i = 0; i < SLOW_CLIENTS; i++)
		ASSERT_EQ(pollers[i].ok);
	ASSERT_EQ(ts_get_number(fx.ctx, fx.device, ELK_MODBUS_HOLDING, 0, &total), ELK_OK);
	ASSERT_MSG(total > 0 && total <= (double)(wall + TICK_SLACK_MS),
		   "summed elapsed-ms %.0f over %llu ms", total, (unsigned long long)wall);
}
#endif
