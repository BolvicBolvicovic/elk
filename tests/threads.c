/* Thread safety of the library: one context used by a serving thread, host threads and a client
 * at once, callbacks that call back into the context, and a stop from another thread. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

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
	elk_device_t*	dev;
	elk_endpoint_t*	endpoint;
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
static void
reentrant_read(void* user, elk_device_t* dev, const elk_access_t* access)
{
	fx_t*	fx    = user;
	double	value = 0;

	(void)access;
	atomic_fetch_add(&fx->hook_calls, 1);
	if (elk_device_get_value(dev, ELK_HOLDING, 2, &value) != ELK_OK ||
	    elk_device_set_value(dev, ELK_HOLDING, 2, value + 1) != ELK_OK)
		return;
}

static int
reentrant_fc(void* user, elk_device_t* dev, uint8_t unit, uint8_t fc, const uint8_t* data, size_t len,
	     uint8_t* reply, size_t cap, size_t* reply_len)
{
	fx_t* fx = user;

	(void)unit; (void)fc; (void)data; (void)len; (void)cap;
	atomic_fetch_add(&fx->fc_calls, 1);
	if (elk_device_set_value(dev, ELK_HOLDING, 3, 7) != ELK_OK)
		return 4;
	reply[0]   = 0x2a;
	*reply_len = 1;
	return 0;
}

static void*
serve_thread(void* arg)
{
	fx_t* fx = arg;

	elk_endpoint_run(fx->endpoint);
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

		if (elk_device_set_value(h->fx->dev, ELK_HOLDING, h->address, i % 60000) != ELK_OK ||
		    elk_device_get_value(h->fx->dev, ELK_HOLDING, h->address, &value) != ELK_OK ||
		    value != (double)(i % 60000))
			h->ok = false;
	}
	return NULL;
}

static bool
fx_start(fx_t* fx)
{
	elk_endpoint_options_t o = elk_endpoint_options_defaults();

	memset(fx, 0, sizeof(*fx));
	fx->port = ts_free_port();
	if (fx->port == 0 ||
	    elk_create(&fx->ctx) != ELK_OK ||
	    elk_add_device(fx->ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "threads", &fx->dev) != ELK_OK ||
	    elk_device_add_endpoint(fx->dev, "ep") != ELK_OK)
		return false;
	for (uint32_t i = 0; i < 4; i++)
	{
		elk_point_t p = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = i, .type = ELK_TYPE_U16, .readable = true };

		if (elk_device_add_point(fx->dev, &p) != ELK_OK)
			return false;
	}
	o.id   = "ep";
	o.port = fx->port;
	if (elk_endpoint_create(fx->ctx, &o, &fx->endpoint) != ELK_OK)
		return false;
	fx->serving = pthread_create(&fx->thread, NULL, serve_thread, fx) == 0;
	return fx->serving;
}

/* Stops from this thread (not a signal); returns how long elk_endpoint_run took to return. */
static u64
fx_stop(fx_t* fx)
{
	u64 start = os_now_ms();

	if (fx->serving)
	{
		elk_endpoint_stop(fx->endpoint);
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
	elk_client_options_t o      = elk_client_options_defaults();
	elk_client_t*	client = NULL;

	o.port       = fx->port;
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

		if (elk_client_read_holding_registers(client, 1, 0, 2, regs) != ELK_OK ||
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
	size_t			reply_len = 0;
	double			value = 0;
	fx_t			fixture = { 0 };

	DEFER(fx_cleanup, &fixture);
	ASSERT_EQ(fx_start(&fixture));
	ASSERT_EQ(elk_point_on_read(fixture.dev, ELK_HOLDING, 0, reentrant_read, &fixture), ELK_OK);
	ASSERT_EQ(elk_device_add_function_code(fixture.dev, CUSTOM_FC, reentrant_fc, &fixture), ELK_OK);
	client = client_for(&fixture);
	ASSERT_EQ(client != NULL);
	DEFER(ts_defer_client_close, &client);
	ASSERT_EQ(elk_client_read_holding_registers(client, 1, 0, 1, regs), ELK_OK);
	ASSERT_EQ(elk_client_read_holding_registers(client, 1, 0, 1, regs), ELK_OK);
	ASSERT_EQ(atomic_load(&fixture.hook_calls), 2);
	ASSERT_EQ(elk_device_get_value(fixture.dev, ELK_HOLDING, 2, &value) == ELK_OK && value == 2);
	{
		elk_request_t request = { .unit = 1, .function_code = CUSTOM_FC, .reply = reply, .reply_cap = sizeof(reply) };

		ASSERT_EQ(elk_client_request(client, &request), ELK_OK);
		reply_len = request.reply_len;
	}
	ASSERT_EQ(reply_len == 1 && reply[0] == 0x2a && atomic_load(&fixture.fc_calls) == 1);
	ASSERT_EQ(fx_stop(&fixture) < STOP_BOUND_MS);
}

/* elk_run() with devices and no endpoint sleeps out each frame without the lock, so a host thread
 * gets in between frames. */
TEST(RunWithoutAnEndpointLetsHostThreadsIn)
{
	elk_t*		ctx = NULL;
	elk_device_t*	dev = NULL;
	elk_point_t	p   = { .id.modbus.space = ELK_HOLDING, .type = ELK_TYPE_U16, .readable = true };
	pthread_t	thread;
	u64		worst = 0;

	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "idle", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_point(dev, &p), ELK_OK);
	ASSERT_EQ(pthread_create(&thread, NULL, run_thread, ctx), 0);
	for (u32 i = 0; i < IDLE_CALLS; i++)
	{
		double	value = 0;
		u64	start;
		u64	took;

		/* Land the calls at random points of the frames, the run thread at work. */
		nanosleep(&(struct timespec){ .tv_nsec = 3000000 }, NULL);
		start = os_now_ms();

		ASSERT_EQ(elk_device_get_value(dev, ELK_HOLDING, 0, &value), ELK_OK);
		took  = os_now_ms() - start;
		worst = took > worst ? took : worst;
	}
	elk_stop(ctx);
	pthread_join(thread, NULL);
	ASSERT_MSG(worst < IDLE_CALL_MS, "slowest call %llu ms", (unsigned long long)worst);
}
