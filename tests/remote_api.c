/* Remotes with the C API only (no config): declaring them, names, limits, option checks, the state
 * a remote reports, and the host requests ts_remote_write16()/ts_remote_read16() queue. */
#include "vtest.h"
#include "elk.h"
#include <pthread.h>
#include "tests/tests_utils/test_support.h"
#include <stdio.h>
#include <string.h>

TS_CONTEXT_PER_TEST(ts_ctx)

TEST(RemoteApiDeclaresAndReportsRemotes)
{
	elk_client_options_t	o = { 0 };
	elk_remote_info_t	info;

	o.port = 4242;
	ASSERT_EQ(ts_remote_count(ts_ctx), 0);
	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &o, &ELK_MODBUS_UNIT(7)), ELK_OK);
	ASSERT_EQ(ts_remote_count(ts_ctx), 1);
	ASSERT_EQ(elk_remote_info(ts_ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(!info.ok && !info.has_replied && info.device.address == 7 && info.sent == 0);
	ASSERT_EQ(info.address, "tcp 127.0.0.1:4242");
	ASSERT_EQ(ts_remote_info_at(ts_ctx, 0, &info) == ELK_OK && strcmp(info.name, "plc") == 0);
	ASSERT_EQ(ts_remote_info_at(ts_ctx, 1, &info), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_info(ts_ctx, "nope", &info), ELK_ERR_INVALID);

	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &o, &ELK_MODBUS_UNIT(1)), ELK_ERR_INVALID);		/* duplicate */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "already exists") != NULL);
	ASSERT_EQ(elk_add_remote(ts_ctx, "bad name", &o, &ELK_MODBUS_UNIT(1)), ELK_ERR_INVALID);
	ASSERT_EQ(elk_add_remote(ts_ctx, "x", &o, &ELK_MODBUS_UNIT(0)), ELK_ERR_INVALID);
	ASSERT_EQ(elk_add_remote(ts_ctx, NULL, &o, &ELK_MODBUS_UNIT(1)), ELK_ERR_INVALID);
	ASSERT_EQ(elk_add_remote(ts_ctx, "x", NULL, &ELK_MODBUS_UNIT(1)), ELK_ERR_INVALID);
	o.address = "plc.example";
	ASSERT_EQ(elk_add_remote(ts_ctx, "x", &o, &ELK_MODBUS_UNIT(1)), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "IP address") != NULL);
	o.address = "127.0.0.1";
	o.port = 1;
	for (u32 i = 1; i < ELK_MAX_REMOTES; i++)
	{
		char name[8];

		snprintf(name, sizeof(name), "r%u", i);
		ASSERT_EQ(elk_add_remote(ts_ctx, name, &o, &ELK_MODBUS_UNIT(1)), ELK_OK);
	}
	ASSERT_EQ(elk_add_remote(ts_ctx, "one-too-many", &o, &ELK_MODBUS_UNIT(1)), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "too many remotes") != NULL);
}

TEST(RemoteApiQueuesHostRequests)
{
	elk_t*		other = NULL;
	elk_client_options_t	o = { 0 };
	elk_endpoint_options_t	so = { 0 };
	const char*	silent = NULL;
	elk_remote_info_t	info;
	elk_point_t		reg = { .name = "reg", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 7), .type = ELK_TYPE_U16 };
	elk_point_t		bit = { .name = "bit", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 6), .type = ELK_TYPE_BOOL };
	elk_point_t		text = { .name = "text", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_STRING,
					 .length = 2, .text = "ab" };

	ASSERT_EQ(elk_create(&other), ELK_OK);
	DEFER(ts_defer_destroy, &other);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(other, &(elk_device_options_t){ .name = "stranger", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &reg), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bit), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &text), ELK_OK);
	ASSERT_EQ(elk_device_add_point(other, "stranger", &reg), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(other, "stranger", "ep"), ELK_OK);
	/* The PLC is an endpoint that is never stepped: it accepts the connection and never answers. */
	so.name = "ep";
	so.port = ts_free_port();
	ASSERT_EQ(so.port != 0);
	ASSERT_EQ(ts_endpoint_create(other, &so, &silent), ELK_OK);
	o.port = so.port;
	o.timeout_ms = 60000;
	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);

	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, 42), ELK_OK);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 2, ELK_MODBUS_COIL, 4, 1), ELK_OK);
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_INPUT, 3, "dev", ELK_MODBUS_HOLDING, 7), ELK_OK);
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_DISCRETE, 2, "dev", ELK_MODBUS_COIL, 6), ELK_OK);
	ASSERT_EQ(elk_remote_info(ts_ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.queued + info.sent, 4);

	ASSERT_EQ(ts_remote_write16(ts_ctx, "nope", 0, ELK_MODBUS_HOLDING, 3, 1), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "nope") != NULL);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_INPUT, 3, 1), ELK_ERR_INVALID);	/* read-only table */
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 65536, 1), ELK_ERR_INVALID);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 248, ELK_MODBUS_HOLDING, 3, 1), ELK_ERR_INVALID);
	{
		/* The device of a remote target is a unit 1-247, or left out for the remote's own unit. */
		elk_target_t	t = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 3), .type = ELK_TYPE_U16 };
		elk_value_t	one = ELK_U16(1);

		t.device = ELK_MODBUS_UNIT(0);
		ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &t, &one), ELK_ERR_INVALID);
		ASSERT(strstr(elk_last_error(ts_ctx), "remote's own unit") != NULL);
		t.device = ELK_MODBUS_UNIT(248);
		ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &t, &one), ELK_ERR_INVALID);
		t.device = ELK_MQTT("/x");
		ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &t, &one), ELK_ERR_INVALID);
	}
	ASSERT_EQ(ts_remote_write16(ts_ctx, NULL, 0, ELK_MODBUS_HOLDING, 3, 1), ELK_ERR_INVALID);
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_INPUT, 3, "dev", ELK_MODBUS_HOLDING, 8), ELK_ERR_INVALID);	/* no point */
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_INPUT, 3, "dev", ELK_MODBUS_COIL, 6), ELK_ERR_INVALID);	/* register into a bit */
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_COIL, 3, "dev", ELK_MODBUS_HOLDING, 7), ELK_ERR_INVALID);	/* bit into a register */
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, "dev", ELK_MODBUS_HOLDING, 20), ELK_ERR_INVALID);	/* string */
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, "stranger", ELK_MODBUS_HOLDING, 7), ELK_ERR_INVALID);
	ASSERT_EQ(ts_remote_read16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, NULL, ELK_MODBUS_HOLDING, 7), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_info(ts_ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.queued + info.sent, 4);

	/* The queue holds 16 behind the one in flight; the rest is refused and counted. */
	for (uint32_t i = 0; i < 13; i++)
		ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, (uint16_t)i), ELK_OK);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, 99), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "queue full") != NULL);
	ASSERT_EQ(elk_remote_info(ts_ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.dropped, 1);
}

/* The PLC of the tests below: an endpoint with holding register 3, stepped by the test itself. */
static elk_t*
plc_create(uint16_t* port)
{
	elk_t*			plc = NULL;
	const char*		endpoint = NULL;
	elk_endpoint_options_t	so = { 0 };
	elk_point_t		reg = { .name = "reg", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 3), .type = ELK_TYPE_U16 };

	if (elk_create(&plc) != ELK_OK)
		return NULL;
	so.name   = "ep";
	so.port = *port = ts_free_port();
	if (elk_add_device(plc, &(elk_device_options_t){ .name = "plc", .ids = { ELK_MODBUS_UNIT(1) } }) != ELK_OK ||
	    elk_device_add_point(plc, "plc", &reg) != ELK_OK ||
	    elk_device_add_endpoint(plc, "plc", "ep") != ELK_OK ||
	    ts_endpoint_create(plc, &so, &endpoint) != ELK_OK)
	{
		elk_destroy(plc);
		return NULL;
	}
	return plc;
}

TEST(RemoteApiStepServesRemotesWithoutEndpointsOrDevices)
{
	elk_t*			plc = NULL;
	elk_client_options_t	o = { 0 };
	elk_remote_info_t	info = { 0 };
	elk_poll_fd_t		fds[8];
	size_t			n = 0;
	int			timeout = -1;
	uint16_t		port = 0;
	double			value = 0;

	plc = plc_create(&port);
	DEFER(ts_defer_destroy, &plc);
	ASSERT(plc != NULL);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	o.port       = port;
	o.timeout_ms = 60000;
	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, 42), ELK_OK);

	/* A host loop gets the socket of the request in flight and the next deadline. */
	ASSERT_EQ(elk_poll_fds(ts_ctx, fds, 8, &n, &timeout), ELK_OK);
	ASSERT_EQ(n, 1);
	ASSERT(timeout > 0 && timeout <= 1000);

	for (u32 i = 0; i < 300 && !info.has_replied; i++)
	{
		ASSERT_EQ(elk_step(plc, 0), ELK_OK);
		ASSERT_EQ(elk_step(ts_ctx, 10), ELK_OK);
		ASSERT_EQ(elk_remote_info(ts_ctx, "plc", &info), ELK_OK);
	}
	ASSERT(info.ok && info.sent == 1);
	ASSERT_EQ(ts_get_number(plc, "plc", ELK_MODBUS_HOLDING, 3, &value), ELK_OK);
	ASSERT_EQ(value, 42.0);

	/* A stop makes the host step at once and ends that run; a later step serves the remotes again. */
	elk_stop(ts_ctx);
	ASSERT_EQ(elk_poll_fds(ts_ctx, fds, 8, &n, &timeout), ELK_OK);
	ASSERT(n == 0 && timeout == 0);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	ASSERT_EQ(elk_poll_fds(ts_ctx, fds, 8, &n, &timeout), ELK_OK);
	ASSERT(timeout > 0);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);
}

static void*
run_context(void* arg)
{
	(void)elk_run(arg);
	return NULL;
}

TEST(RemoteApiRunWithoutAnEndpointWaitsWithoutTheLock)
{
	elk_t*			plc = NULL;
	elk_client_options_t	o = { 0 };
	elk_remote_info_t	info = { 0 };
	pthread_t		thread;
	uint16_t		port = 0;
	u64			start;
	u64			took;

	/* The PLC is never stepped, so the request stays in flight and elk_run() waits on it. */
	plc = plc_create(&port);
	DEFER(ts_defer_destroy, &plc);
	ASSERT(plc != NULL);
	o.port       = port;
	o.timeout_ms = 60000;
	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "plc", 0, ELK_MODBUS_HOLDING, 3, 42), ELK_OK);
	ASSERT_EQ(pthread_create(&thread, NULL, run_context, ts_ctx), 0);
	start = elk_now_ms();
	for (u32 i = 0; i < 100; i++)
		(void)elk_remote_info(ts_ctx, "plc", &info);
	took = elk_now_ms() - start;
	elk_stop(ts_ctx);
	pthread_join(thread, NULL);
	ASSERT_MSG(took < 2000, "100 calls took %llu ms", (unsigned long long)took);
}

/* A PLC with typed points: a U32 pair, a low-word-first F32 pair, an S16, a coil and an S64. */
static elk_t*
typed_plc_create(uint16_t* port)
{
	elk_t*			plc = NULL;
	const char*		endpoint = NULL;
	elk_endpoint_options_t	so = { 0 };
	elk_point_t		points[] = {
		{ .name = "holding-10", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U32 },
		{ .name = "holding-20", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_F32, .word_order = ELK_WORDS_LOW_FIRST },
		{ .name = "holding-30", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 30), .type = ELK_TYPE_S16 },
		{ .name = "coil-5", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 5),     .type = ELK_TYPE_BOOL },
		{ .name = "holding-40", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 40), .type = ELK_TYPE_S64 },
	};

	if (elk_create(&plc) != ELK_OK)
		return NULL;
	so.name   = "ep";
	so.port = *port = ts_free_port();
	if (elk_add_device(plc, &(elk_device_options_t){ .name = "plc", .ids = { ELK_MODBUS_UNIT(1) } }) != ELK_OK)
	{
		elk_destroy(plc);
		return NULL;
	}
	for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++)
	{
		if (elk_device_add_point(plc, "plc", &points[i]) != ELK_OK)
		{
			elk_destroy(plc);
			return NULL;
		}
	}
	if (elk_device_add_endpoint(plc, "plc", "ep") != ELK_OK ||
	    ts_endpoint_create(plc, &so, &endpoint) != ELK_OK)
	{
		elk_destroy(plc);
		return NULL;
	}
	return plc;
}

/* Steps the PLC and the context until the remote has answered `replies` requests. */
static void
typed_run(elk_t* plc, uint64_t replies)
{
	elk_remote_info_t	info = { 0 };

	for (uint32_t i = 0; i < 600 && info.replied < replies; i++)
	{
		(void)elk_step(plc, 0);
		(void)elk_step(ts_ctx, 5);
		(void)elk_remote_info(ts_ctx, "plc", &info);
	}
}

TEST(RemoteApiWritesAndReadsTypedValues)
{
	elk_t*			plc = NULL;
	elk_client_options_t	o = { 0 };
	uint16_t		port = 0;
	double			value = 0;
	elk_target_t		u32t = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U32 };
	elk_target_t		f32t = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_F32,
					 .word_order = ELK_WORDS_LOW_FIRST };
	elk_target_t		s16t = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 30), .type = ELK_TYPE_S16 };
	elk_target_t		s64t = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 40), .type = ELK_TYPE_S64 };
	elk_target_t		coilt = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 5), .type = ELK_TYPE_BOOL };
	elk_value_t		big = ELK_U32(305419896);	/* 0x12345678 */
	elk_value_t		half = ELK_F32(1.5f);
	elk_value_t		minus = ELK_S16(-7);
	elk_value_t		on = ELK_BOOL(true);
	elk_point_t		wide = { .name = "wide", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U32 };
	elk_point_t		real = { .name = "real", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 3), .type = ELK_TYPE_F32 };
	elk_point_t		small = { .name = "small", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 5), .type = ELK_TYPE_S16 };

	plc = typed_plc_create(&port);
	DEFER(ts_defer_destroy, &plc);
	ASSERT(plc != NULL);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	o.port       = port;
	o.timeout_ms = 60000;
	ASSERT_EQ(elk_add_remote(ts_ctx, "plc", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);

	/* A U32 and an F32 take two registers (function code 16), an S16 one, whatever the type says. */
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &u32t, &big), ELK_OK);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &f32t, &half), ELK_OK);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &s16t, &minus), ELK_OK);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &coilt, &on), ELK_OK);
	typed_run(plc, 4);
	ASSERT_EQ(ts_get_number(plc, "plc", ELK_MODBUS_HOLDING, 10, &value), ELK_OK);
	ASSERT_EQ(value, 305419896.0);
	ASSERT_EQ(ts_get_number(plc, "plc", ELK_MODBUS_HOLDING, 20, &value), ELK_OK);
	ASSERT_EQ(value, 1.5);
	ASSERT_EQ(ts_get_number(plc, "plc", ELK_MODBUS_HOLDING, 30, &value), ELK_OK);
	ASSERT_EQ(value, -7.0);
	ASSERT_EQ(ts_get_number(plc, "plc", ELK_MODBUS_COIL, 5, &value), ELK_OK);
	ASSERT_EQ(value, 1.0);

	/* The same targets read back into points of a local device, decoded with their own orders. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "local", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "local", &wide), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "local", &real), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "local", &small), ELK_OK);
	ASSERT_EQ(elk_remote_read(ts_ctx, "plc", &u32t, "local", ts_find_point(ts_ctx, "local", ELK_MODBUS_HOLDING, 1)), ELK_OK);
	ASSERT_EQ(elk_remote_read(ts_ctx, "plc", &f32t, "local", ts_find_point(ts_ctx, "local", ELK_MODBUS_HOLDING, 3)), ELK_OK);
	ASSERT_EQ(elk_remote_read(ts_ctx, "plc", &s16t, "local", ts_find_point(ts_ctx, "local", ELK_MODBUS_HOLDING, 5)), ELK_OK);
	typed_run(plc, 7);
	ASSERT_EQ(ts_get_number(ts_ctx, "local", ELK_MODBUS_HOLDING, 1, &value), ELK_OK);
	ASSERT_EQ(value, 305419896.0);
	ASSERT_EQ(ts_get_number(ts_ctx, "local", ELK_MODBUS_HOLDING, 3, &value), ELK_OK);
	ASSERT_EQ(value, 1.5);
	ASSERT_EQ(ts_get_number(ts_ctx, "local", ELK_MODBUS_HOLDING, 5, &value), ELK_OK);
	ASSERT_EQ(value, -7.0);

	/* A value of another type than the target's, or one a remote cannot carry exactly, is refused
	 * before anything is queued. */
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &s16t, &big), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "type") != NULL);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &u32t, &minus), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &u32t, &half), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &coilt, &big), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &u32t, &on), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &(elk_target_t){ .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_STRING,
								      .length = 2 }, &ELK_TEXT("ab")), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &s64t, &ELK_S64(((int64_t)1 << 53) + 1)), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "2^53") != NULL);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &s64t, &ELK_S64(-((int64_t)1 << 53))), ELK_OK);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &(elk_target_t){ .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 1), .type = ELK_TYPE_U16 }, &big),
		  ELK_ERR_INVALID);	/* a coil is a bit: it takes a bool */
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &(elk_target_t){ .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 65535), .type = ELK_TYPE_U32 }, &big),
		  ELK_ERR_INVALID);	/* runs past the last address */
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &(elk_target_t){ .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U32,
								      .word_order = (elk_word_order_t)5 }, &big), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", NULL, &big), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remote_write(ts_ctx, "plc", &u32t, NULL), ELK_ERR_INVALID);
}
