/* The Modbus client (elk_client_*) against a real library endpoint. The endpoint runs on its own
 * thread and only ever talks to the client over a socket (or a PTY): the client never steps it. */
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

enum
{
	CUSTOM_FC       = 0x41,	/* reverses its data */
	SILENT_FC       = 0x42,	/* counts the request and never answers */
	REFUSING_FC     = 0x43,	/* answers exception 0x05 */
	HOLDING_COUNT   = 10,
	COIL_COUNT      = 16,
	CALL_TIMEOUT_MS  = 200,
};

typedef struct fx_t fx_t;

struct fx_t
{
	elk_t*		ctx;
	const char*	endpoint;
	elk_transport_t		transport;
	u16			port;
	pthread_t		thread;
	bool			serving;
	atomic_bool		stop;
	atomic_int		silent_hits;
};

/* One request on unit 1; *n gets the reply length. */
static elk_result_t
ask(elk_client_t* c, uint8_t fc, const uint8_t* data, size_t data_len, uint8_t* reply, size_t reply_cap, size_t* n)
{
	elk_modbus_request_t	r = { .unit = 1, .payload.raw.function_code = fc, .payload.raw.data = data, .payload.raw.data_len = data_len,
				      .payload.raw.reply = reply, .payload.raw.reply_cap = reply_cap, .payload.raw.reply_len = 99 };
	elk_result_t		err = elk_modbus_request(c, &r);

	*n = r.payload.raw.reply_len;
	return err;
}

static void
reverse_fn(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	const uint8_t*	data = call->payload.modbus.data;
	size_t		len  = call->payload.modbus.len;

	(void)user; (void)ctx; (void)device;
	if (len > reply->cap)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION;
		reply->modbus_exception = 3;
		return;
	}
	for (size_t i = 0; i < len; i++)
		reply->data[i] = data[len - 1 - i];
	reply->len = len;
}

static void
silent_fn(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	(void)ctx; (void)device; (void)call;
	atomic_fetch_add(&((fx_t*)user)->silent_hits, 1);
	reply->kind = ELK_REPLY_NONE;
}

static void
refusing_fn(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	(void)user; (void)ctx; (void)device; (void)call;
	reply->kind = ELK_REPLY_MODBUS_EXCEPTION;
	reply->modbus_exception = 5;
}

static void*
server_thread(void* arg)
{
	fx_t* fx = arg;

	while (!atomic_load(&fx->stop))
		(void)elk_step(fx->ctx, 5);
	return NULL;
}

static bool
server_up(fx_t* fx)
{
	elk_endpoint_options_t o = { 0 };

	o.id   = "ep";
	o.transport = fx->transport;
	o.port = fx->port;
	ts_endpoint_create(fx->ctx, &o, &fx->endpoint);
	if (!fx->endpoint)
		return false;
	atomic_store(&fx->stop, false);
	fx->serving = pthread_create(&fx->thread, NULL, server_thread, fx) == 0;
	return fx->serving;
}

static void
server_down(fx_t* fx)
{
	if (!fx->endpoint)
		return;
	if (fx->serving)
	{
		atomic_store(&fx->stop, true);
		pthread_join(fx->thread, NULL);
		fx->serving = false;
	}
	elk_remove_endpoint(fx->ctx, fx->endpoint);
	fx->endpoint = NULL;
}

/* One device (unit 1) with holding 0-9 = 100+i, input 0-3 = 200+i, coils 0-15 (odd on) and
 * discrete inputs 0-7 (even on), plus the three function codes above. */
/* Typed points for elk_client_read()/elk_client_write(): holding 100 S16, 101 U32, 103 S32, 105 F32,
 * 107 U64, 111 S64, 115 F64, 119 string (4 registers), 123 U32 low word first, 125 U16 little
 * bytes; coil 100. All readable and writable. */
static bool
add_typed_points(elk_t* ctx, const char* device)
{
	elk_point_t pts[] = {
		{ .name = "holding-100", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 100), .type = ELK_TYPE_S16, .value.as_s16 = -5 },
		{ .name = "holding-101", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 101), .type = ELK_TYPE_U32, .value.as_u32 = 70000 },
		{ .name = "holding-103", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 103), .type = ELK_TYPE_S32, .value.as_s32 = -70000 },
		{ .name = "holding-105", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 105), .type = ELK_TYPE_F32, .value.as_f32 = 1.5f },
		{ .name = "holding-107", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 107), .type = ELK_TYPE_U64, .value.as_u64 = 9007199254740993ull },
		{ .name = "holding-111", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 111), .type = ELK_TYPE_S64, .value.as_s64 = -9007199254740993ll },
		{ .name = "holding-115", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 115), .type = ELK_TYPE_F64, .value.as_f64 = 2.25 },
		{ .name = "holding-119", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 119), .type = ELK_TYPE_STRING, .length = 4, .text = "hello" },
		{ .name = "holding-123", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 123), .type = ELK_TYPE_U32, .word_order = ELK_WORDS_LOW_FIRST, .value.as_u32 = 123456 },
		{ .name = "holding-125", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 125), .type = ELK_TYPE_U16, .byte_order = ELK_BYTES_LITTLE, .value.as_u16 = 0x1234 },
		{ .name = "coil-100", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 100), .type = ELK_TYPE_BOOL, .value.as_bool = true },
	};

	for (size_t i = 0; i < sizeof(pts) / sizeof(pts[0]); i++)
	{
		pts[i].readable = true;
		if (elk_device_add_point(ctx, device, &pts[i]) != ELK_OK)
			return false;
	}
	return true;
}

static bool
fx_start(fx_t* fx, elk_transport_t mode)
{

	memset(fx, 0, sizeof(*fx));
	fx->transport = mode;
	fx->port = ts_free_port();
	elk_create(&fx->ctx);
	if (!fx->ctx || fx->port == 0)
		return false;
	elk_add_device(fx->ctx, &(elk_device_options_t){ .name = "client-test", .ids = { ELK_MODBUS_UNIT(1) } });
	if (elk_device_add_endpoint(fx->ctx, "client-test", "ep") != ELK_OK)
		return false;
	if (!ts_add_u16_points(fx->ctx, "client-test", ELK_MODBUS_HOLDING, 40, 100))
		return false;
	if (!ts_add_u16_points(fx->ctx, "client-test", ELK_MODBUS_INPUT, 4, 200) ||
	    !add_typed_points(fx->ctx, "client-test"))
		return false;
	for (uint32_t i = 0; i < COIL_COUNT; i++)
	{
		elk_point_t p = { .name = ts_point_name(ELK_MODBUS_COIL, i), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, i), .type = ELK_TYPE_BOOL, .value.as_bool = i & 1, .readable = true };

		if (elk_device_add_point(fx->ctx, "client-test", &p) != ELK_OK)
			return false;
	}
	for (uint32_t i = 0; i < 8; i++)
	{
		elk_point_t p = { .name = ts_point_name(ELK_MODBUS_DISCRETE, i), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, i), .type = ELK_TYPE_BOOL, .value.as_bool = !(i & 1), .readable = true };

		if (elk_device_add_point(fx->ctx, "client-test", &p) != ELK_OK)
			return false;
	}
	return elk_device_add_function(fx->ctx, "client-test", &(elk_function_t){ .name = "reverse", .id.modbus = CUSTOM_FC, .fn = reverse_fn, .user = fx }) == ELK_OK &&
	       elk_device_add_function(fx->ctx, "client-test", &(elk_function_t){ .name = "silent", .id.modbus = SILENT_FC, .fn = silent_fn, .user = fx }) == ELK_OK &&
	       elk_device_add_function(fx->ctx, "client-test", &(elk_function_t){ .name = "refusing", .id.modbus = REFUSING_FC, .fn = refusing_fn, .user = fx }) == ELK_OK &&
	       server_up(fx);
}

/* Stops the endpoint and destroys the context; safe on a half-started fixture. */
static void
fx_stop(void* arg)
{
	fx_t* fx = arg;

	server_down(fx);
	if (fx->ctx)
		elk_destroy(fx->ctx);
	fx->ctx = NULL;
}

static elk_client_t*
client_for(const fx_t* fx, uint32_t retries)
{
	elk_client_options_t o      = { 0 };
	elk_client_t*	client = NULL;

	o.transport       = fx->transport;
	o.port       = fx->port;
	o.timeout_ms = CALL_TIMEOUT_MS;
	o.retries    = retries;
	elk_client_open(&o, &client);
	return client;
}

/* Every typed call, in the framing of fx->transport. */
static void
exercise_all_calls(elk_client_t* c)
{
	uint8_t		bits[COIL_COUNT];
	uint16_t	regs[8];
	uint16_t	back[8];
	uint8_t		ids[252];
	size_t		ids_len = 0;
	size_t		n = 0;
	uint8_t		reply[8];

	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 5, regs), ELK_OK);
	for (int i = 0; i < 5; i++)
		ASSERT_EQ(regs[i], 100 + i);
	ASSERT_EQ(ts_read_input_registers(c, 1, 1, 3, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 201 && regs[1] == 202 && regs[2] == 203);
	ASSERT_EQ(ts_read_coils(c, 1, 0, COIL_COUNT, bits), ELK_OK);
	for (int i = 0; i < COIL_COUNT; i++)
		ASSERT_EQ(bits[i], (i & 1));
	ASSERT_EQ(ts_read_discrete_inputs(c, 1, 0, 8, bits), ELK_OK);
	for (int i = 0; i < 8; i++)
		ASSERT_EQ(bits[i], !(i & 1));

	ASSERT_EQ(ts_write_coil(c, 1, 0, true), ELK_OK);
	ASSERT_EQ(ts_read_coils(c, 1, 0, 2, bits), ELK_OK);
	ASSERT_EQ(bits[0] == 1 && bits[1] == 1);
	ASSERT_EQ(ts_write_register(c, 1, 0, 0xBEEF), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 0xBEEF);

	{
		uint8_t on[11] = { 1, 0, 1, 1, 0, 0, 0, 1, 1, 1, 0 };

		ASSERT_EQ(ts_write_coils(c, 1, 2, 11, on), ELK_OK);
		ASSERT_EQ(ts_read_coils(c, 1, 2, 11, bits), ELK_OK);
		ASSERT_EQ(bits, on, 11);
	}
	{
		uint16_t w[3] = { 11, 22, 33 };

		ASSERT_EQ(ts_write_registers(c, 1, 10, 3, w), ELK_OK);
		ASSERT_EQ(ts_read_holding_registers(c, 1, 10, 3, regs), ELK_OK);
		ASSERT_EQ(regs, w, sizeof(w));
	}
	ASSERT_EQ(ts_write_register(c, 1, 20, 0x00F0), ELK_OK);
	ASSERT_EQ(ts_modbus_mask_write_register(c, 1, 20, 0x00FF, 0x0F00), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 20, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 0x0FF0);
	{
		uint16_t w[2] = { 7, 8 };

		ASSERT_EQ(ts_modbus_read_write_registers(c, 1, 30, 2, back, 30, 2, w), ELK_OK);
		ASSERT_EQ(back[0] == 7 && back[1] == 8);
	}

	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 1, 0, ids, sizeof(ids), &ids_len, NULL), ELK_OK);
	ASSERT_EQ(ids_len >= 3 && ids[0] == 0);

	{
		uint8_t data[3] = { 1, 2, 3 };

		ASSERT_EQ(ask(c, CUSTOM_FC, data, 3, reply, sizeof(reply), &n), ELK_OK);
		ASSERT_EQ(n == 3 && reply[0] == 3 && reply[1] == 2 && reply[2] == 1);
	}
}

TEST(ClientOptionsAndOpenErrors)
{
	elk_client_options_t o = { 0 };

	ASSERT_EQ(elk_client_open(NULL, &(elk_client_t*){ NULL }) != ELK_OK);
	ASSERT_EQ(strlen(elk_last_error(NULL)) > 0);

	o.address = "not an ip!";
	ASSERT_EQ(elk_client_open(&o, &(elk_client_t*){ NULL }) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(NULL), "not an ip!") != NULL);
	o.address = "127.0.0.1";


	o.transport = ELK_TRANSPORT_RTU_PTY;
	ASSERT_EQ(elk_client_open(&o, &(elk_client_t*){ NULL }) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(NULL), "not a client transport") != NULL);
	o.transport = ELK_TRANSPORT_TCP;

	o.tls_enabled = true;
	o.transport        = ELK_TRANSPORT_UDP;
	ASSERT_EQ(elk_client_open(&o, &(elk_client_t*){ NULL }) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(NULL), "TLS") != NULL);
	o.tls_enabled = false;
	o.transport        = ELK_TRANSPORT_TCP;

	o.transport = ELK_TRANSPORT_RTU_DEVICE;
	o.path = NULL;
	ASSERT_EQ(elk_client_open(&o, &(elk_client_t*){ NULL }) != ELK_OK);
	o.transport = ELK_TRANSPORT_TCP;

	{
		elk_client_t* c = NULL;
		elk_client_open(&o, &c);
		DEFER(ts_defer_client_close, &c);

		ASSERT_EQ(c != NULL);
		ASSERT_EQ(strlen(elk_last_error(NULL)), 0);	/* a success clears it */
		ASSERT_EQ(elk_client_last_error(c), "");
		ASSERT_EQ(elk_modbus_last_exception(c), 0);
	}
	elk_client_close(NULL);
}

TEST(ClientArgumentChecks)
{
	elk_client_options_t o = { 0 };
	elk_client_t*	c = NULL;
	uint16_t		regs[200];
	uint8_t			bits[2100];
	size_t			n = 7;

	elk_client_open(&o, &c);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 0, regs), ELK_ERR_INVALID);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 126, regs), ELK_ERR_INVALID);
	ASSERT_EQ(ts_read_holding_registers(c, 0, 0, 1, regs), ELK_ERR_INVALID);
	ASSERT_EQ(strlen(elk_client_last_error(c)) > 0);
	ASSERT_EQ(ts_read_coils(c, 1, 0, 2001, bits), ELK_ERR_INVALID);
	ASSERT_EQ(ts_write_registers(c, 1, 0, 124, regs), ELK_ERR_INVALID);
	ASSERT_EQ(ts_write_coils(c, 1, 0, 1969, bits), ELK_ERR_INVALID);
	ASSERT_EQ(ask(c, 0, NULL, 0, NULL, 0, &n), ELK_ERR_INVALID);
	ASSERT_EQ(n, 0);
	ASSERT_EQ(elk_modbus_request(c, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(ts_read_coils(NULL, 1, 0, 1, bits), ELK_ERR_INVALID);
	/* nothing was sent, so no endpoint was ever reached */
}

TEST(ClientTcpEveryCall)
{
	elk_client_t*	c;
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(elk_client_connect(c), ELK_OK);
	exercise_all_calls(c);
}

TEST(ClientFramingOverNetworkModes)
{
	static const elk_transport_t modes[] = {
		ELK_TRANSPORT_UDP, ELK_TRANSPORT_RTU_TCP, ELK_TRANSPORT_RTU_UDP,
		ELK_TRANSPORT_ASCII_TCP, ELK_TRANSPORT_ASCII_UDP,
	};
	static const char* names[] = { "udp", "rtu-tcp", "rtu-udp", "ascii-tcp", "ascii-udp" };

	for (size_t m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
	{
		elk_client_t*	c;
		fx_t			fixture = { 0 };

		test_case = names[m];
		DEFER(fx_stop, &fixture);
		ASSERT_EQ(fx_start(&fixture, modes[m]));
		c = client_for(&fixture, 0);
		DEFER(ts_defer_client_close, &c);
		ASSERT_EQ(c != NULL);
		exercise_all_calls(c);
	}
	test_case = NULL;
}

TEST(ClientExceptionReply)
{
	elk_client_t*	c;
	uint16_t		regs[4];
	size_t			n = 9;
	uint8_t			reply[4];
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 5000, 1, regs), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 2);
	ASSERT_EQ(strstr(elk_client_last_error(c), "exception 0x02") != NULL);
	/* an exception is an answer: the connection stays usable */
	ASSERT_EQ(ts_read_holding_registers(c, 1, 1, 1, regs) == ELK_OK && regs[0] == 101);
	ASSERT_EQ(ts_write_register(c, 1, 5000, 1), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(ts_read_holding_registers(c, 9, 0, 1, regs), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 11);	/* unknown unit: gateway target */
	ASSERT_EQ(ask(c, 0x7F, NULL, 0, reply, sizeof(reply), &n), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c) == 1 && n == 0);
	ASSERT_EQ(ask(c, REFUSING_FC, NULL, 0, reply, sizeof(reply), &n), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 5);
}

TEST(ClientTimeoutRetriesAndRecovery)
{
	elk_client_t*	c;
	uint16_t		regs[1];
	size_t			n = 0;
	u64			t0;
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 2);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	t0 = os_now_ms();
	ASSERT_EQ(ask(c, SILENT_FC, NULL, 0, NULL, 0, &n), ELK_ERR_TIMEOUT);
	ASSERT_EQ(os_now_ms() - t0 >= 3 * CALL_TIMEOUT_MS - 20);
	ASSERT_EQ(atomic_load(&fixture.silent_hits), 3);	/* the call and its two retries */
	ASSERT_EQ(strstr(elk_client_last_error(c), "no reply") != NULL);
	/* the connection was dropped with the timeout, so the next call reconnects and works */
	ASSERT_EQ(ts_read_holding_registers(c, 1, 2, 1, regs) == ELK_OK && regs[0] == 102);

	/* retries are per call: 1 + 5 attempts */
	ts_defer_client_close(&c);
	c = client_for(&fixture, 5);
	ASSERT_EQ(ask(c, SILENT_FC, NULL, 0, NULL, 0, &n), ELK_ERR_TIMEOUT);
	ASSERT_EQ(atomic_load(&fixture.silent_hits), 3 + 6);
}

TEST(ClientUdpTimeoutThenWorks)
{
	elk_client_t*	c;
	uint16_t		regs[1];
	size_t			n = 0;
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_UDP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(ask(c, SILENT_FC, NULL, 0, NULL, 0, &n), ELK_ERR_TIMEOUT);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 3, 1, regs) == ELK_OK && regs[0] == 103);
}

TEST(ClientReconnectsAfterServerRestart)
{
	elk_client_t*	c;
	uint16_t		regs[1];
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, regs), ELK_OK);

	server_down(&fixture);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_IO);
	ASSERT_EQ(strlen(elk_client_last_error(c)) > 0);
	/* nobody listens: connecting fails too, and says so */
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_IO);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "connect") != NULL);

	ASSERT_EQ(server_up(&fixture));
	ASSERT_EQ(ts_read_holding_registers(c, 1, 4, 1, regs) == ELK_OK && regs[0] == 104);
}

TEST(ClientRawRequestAndBroadcast)
{
	elk_client_t*	c;
	uint8_t			reply[300];
	size_t			n = 99;
	uint8_t			data[252];
	uint16_t		regs[1];
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_RTU_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);
	for (size_t i = 0; i < sizeof(data); i++)
		data[i] = (uint8_t)i;
	/* the largest request the protocol allows, the largest reply, a reply buffer that is too small */
	ASSERT_EQ(ask(c, CUSTOM_FC, data, sizeof(data), reply, sizeof(reply), &n), ELK_OK);
	ASSERT_EQ(n == sizeof(data) && reply[0] == 251 && reply[251] == 0);
	ASSERT_EQ(ask(c, CUSTOM_FC, data, 10, reply, 4, &n), ELK_ERR_FRAME);
	ASSERT_EQ(n, 0);
	ASSERT_EQ(ask(c, CUSTOM_FC, data, 253, reply, sizeof(reply), &n), ELK_ERR_INVALID);
	/* unit 0 broadcasts on RTU: sent, nothing awaited, nothing executed (broadcast-execute is off) */
	ASSERT_EQ(ts_write_register(c, 0, 0, 1), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, regs) == ELK_OK && regs[0] == 100);
}

/* A client over a serial line: the endpoint's PTY slave is a device path. */
static void
serial_round_trip(elk_transport_t server_mode, elk_transport_t client_mode)
{
	elk_t*		ctx = NULL;
	elk_point_t		p = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 4242, .readable = true };
	elk_endpoint_options_t so = { 0 };
	elk_client_options_t co = { 0 };
	elk_client_t*	c = NULL;
	uint16_t		regs[2];
	uint16_t		w = 77;
	fx_t			fixture = { 0 };

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	fixture.ctx = ctx;
	DEFER(fx_stop, &fixture);
	elk_add_device(ctx, &(elk_device_options_t){ .name = "serial", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_endpoint(ctx, "serial", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, "serial", &p), ELK_OK);
	p.name = "second";
	p.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	p.ids[0].address = 1;
	ASSERT_EQ(elk_device_add_point(ctx, "serial", &p), ELK_OK);
	so.transport    = server_mode;
	so.id      = "ep";
	ts_endpoint_create(ctx, &so, &fixture.endpoint);
	ASSERT_EQ(fixture.endpoint != NULL);
	atomic_store(&fixture.stop, false);
	fixture.serving = pthread_create(&fixture.thread, NULL, server_thread, &fixture) == 0;
	ASSERT_EQ(fixture.serving);

	co.transport       = client_mode;
	co.path       = elk_endpoint_pty_name(ctx, fixture.endpoint);
	co.timeout_ms = 2000;
	elk_client_open(&co, &c);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 2, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 4242 && regs[1] == 4242);
	ASSERT_EQ(ts_write_registers(c, 1, 1, 1, &w), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 2, regs) == ELK_OK && regs[1] == 77);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 900, 1, regs), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 2);
}

#ifndef _WIN32	/* serial ports and PTYs do not exist on Windows */
TEST(ClientSerialRtuOverPty)
{
	serial_round_trip(ELK_TRANSPORT_RTU_PTY, ELK_TRANSPORT_RTU_DEVICE);
}
#endif

#ifndef _WIN32	/* serial ports and PTYs do not exist on Windows */
TEST(ClientSerialAsciiOverPty)
{
	serial_round_trip(ELK_TRANSPORT_ASCII_PTY, ELK_TRANSPORT_ASCII_DEVICE);
}
#endif

#ifndef _WIN32	/* serial ports and PTYs do not exist on Windows */
TEST(ClientSerialDeviceMissing)
{
	elk_client_options_t o = { 0 };
	elk_client_t*	c;

	o.transport = ELK_TRANSPORT_RTU_DEVICE;
	o.path = "/nonexistent/ttyX";
	elk_client_open(&o, &c);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "/nonexistent/ttyX") != NULL);
}
#endif

TEST(ClientIsIndependentOfAnyContext)
{
	/* Two clients of one endpoint, neither touching the endpoint's context. */
	elk_client_t*	a;
	elk_client_t*	b;
	uint16_t		x[1];
	uint16_t		y[1];
	fx_t			fixture = { 0 };

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	a = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &a);
	b = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &b);
	ASSERT_EQ(ts_read_holding_registers(a, 1, 6, 1, x) == ELK_OK && x[0] == 106);
	ASSERT_EQ(ts_read_holding_registers(b, 1, 7, 1, y) == ELK_OK && y[0] == 107);
	ASSERT_EQ(ts_read_holding_registers(a, 1, 6, 1, x), ELK_OK);
}

/* A target on the fixture: where a value is and how it is encoded. */
static elk_target_t
target(elk_modbus_space_t space, uint32_t address, elk_value_type_t type)
{
	return (elk_target_t){ .ids[0] = ELK_MODBUS_POINT(space, address), .device = ELK_MODBUS_UNIT(1), .type = type };
}

TEST(ClientReadsEveryTypeAsAValue)
{
	elk_client_t*	c;
	fx_t		fixture = { 0 };
	elk_value_t	v;
	char		text[16];
	elk_target_t	t;

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);

	t = target(ELK_MODBUS_HOLDING, 3, ELK_TYPE_U16);		/* from the u16 table: 103 */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_U16);
	ASSERT_EQ(v.value.as_u16, 103);
	t = target(ELK_MODBUS_HOLDING, 100, ELK_TYPE_S16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_s16, -5);
	t = target(ELK_MODBUS_HOLDING, 101, ELK_TYPE_U32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u32, 70000);
	t = target(ELK_MODBUS_HOLDING, 103, ELK_TYPE_S32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_s32, -70000);
	t = target(ELK_MODBUS_HOLDING, 105, ELK_TYPE_F32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_F32);
	ASSERT_EQ(v.value.as_f32 == 1.5f);
	t = target(ELK_MODBUS_HOLDING, 107, ELK_TYPE_U64);		/* above 2^53: exact */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u64 == 9007199254740993ull);
	t = target(ELK_MODBUS_HOLDING, 111, ELK_TYPE_S64);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_s64 == -9007199254740993ll);
	t = target(ELK_MODBUS_HOLDING, 115, ELK_TYPE_F64);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_f64 == 2.25);
	t = target(ELK_MODBUS_HOLDING, 123, ELK_TYPE_U32);
	t.word_order = ELK_WORDS_LOW_FIRST;
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u32, 123456);
	t = target(ELK_MODBUS_HOLDING, 125, ELK_TYPE_U16);
	t.byte_order = ELK_BYTES_LITTLE;
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 0x1234);
	t = target(ELK_MODBUS_INPUT, 2, ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 202);

	t = target(ELK_MODBUS_HOLDING, 119, ELK_TYPE_STRING);
	t.length = 4;
	v = (elk_value_t){ .text = text, .text_size = sizeof(text) };
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_STRING);
	ASSERT_EQ(text, "hello");
	v.text_size = 3;					/* too small for 2 * length + 1 */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_INVALID);
	v.text = NULL;
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_INVALID);

	t = target(ELK_MODBUS_COIL, 1, ELK_TYPE_U16);			/* a bit table is a bool whatever `type` says */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_BOOL);
	ASSERT_EQ(v.value.as_bool);
	t = target(ELK_MODBUS_DISCRETE, 1, ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(!v.value.as_bool);
}

TEST(ClientWritesEveryTypeAsAValue)
{
	elk_client_t*	c;
	fx_t		fixture = { 0 };
	elk_value_t	v;
	elk_value_t	back;
	char		text[16];
	elk_target_t	t;

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);

	t = target(ELK_MODBUS_HOLDING, 100, ELK_TYPE_S16);
	v = (elk_value_t)ELK_S16(-1234);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_s16, -1234);

	t = target(ELK_MODBUS_HOLDING, 101, ELK_TYPE_U32);
	v = (elk_value_t)ELK_U32(4000000000u);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_u32, 4000000000u);

	t = target(ELK_MODBUS_HOLDING, 107, ELK_TYPE_U64);		/* 2^64 - 1, exact */
	v = (elk_value_t)ELK_U64(18446744073709551615ull);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_u64 == 18446744073709551615ull);
	t = target(ELK_MODBUS_HOLDING, 111, ELK_TYPE_S64);		/* INT64_MIN */
	v = (elk_value_t)ELK_S64(INT64_MIN);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_s64 == INT64_MIN);

	t = target(ELK_MODBUS_HOLDING, 105, ELK_TYPE_F32);
	v = (elk_value_t)ELK_F32(-0.5f);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_f32 == -0.5f);

	t = target(ELK_MODBUS_HOLDING, 123, ELK_TYPE_U32);
	t.word_order = ELK_WORDS_LOW_FIRST;
	v = (elk_value_t)ELK_U32(305419896);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_u32, 305419896);

	t = target(ELK_MODBUS_HOLDING, 119, ELK_TYPE_STRING);
	t.length = 4;
	v = (elk_value_t)ELK_TEXT("ab");
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	back = (elk_value_t){ .text = text, .text_size = sizeof(text) };
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(text, "ab");

	t = target(ELK_MODBUS_COIL, 100, ELK_TYPE_BOOL);
	v = (elk_value_t)ELK_BOOL(false);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(!back.value.as_bool);
}

TEST(ClientValueCallsMoveBlocksWithCount)
{
	elk_client_t*	c;
	fx_t		fixture = { 0 };
	elk_value_t	v[4];
	elk_value_t	big[130];
	elk_target_t	t;

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);

	/* A block of raw registers is U16 with a count: holding 0-3 are 100-103. */
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_U16);
	t.count = 4;
	ASSERT_EQ(elk_client_read(c, &t, v), ELK_OK);
	for (int i = 0; i < 4; i++)
		ASSERT_EQ(v[i].value.as_u16, 100 + i);

	/* Bits: coils 0-3 are off, on, off, on. */
	t = target(ELK_MODBUS_COIL, 0, ELK_TYPE_BOOL);
	t.count = 4;
	ASSERT_EQ(elk_client_read(c, &t, v), ELK_OK);
	ASSERT_EQ(v[0].type, ELK_TYPE_BOOL);
	ASSERT_EQ(!v[0].value.as_bool);
	ASSERT_EQ(v[1].value.as_bool);

	/* A block of two-register values, written then read back. */
	t = target(ELK_MODBUS_HOLDING, 4, ELK_TYPE_U32);
	t.count = 2;
	v[0] = (elk_value_t)ELK_U32(70000);
	v[1] = (elk_value_t)ELK_U32(4000000000u);
	ASSERT_EQ(elk_client_write(c, &t, v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &v[2]), ELK_OK);
	ASSERT_EQ(v[2].value.as_u32, 70000u);
	ASSERT_EQ(v[3].value.as_u32, 4000000000u);

	/* Raw registers back, and a block of coils. */
	t = target(ELK_MODBUS_HOLDING, 4, ELK_TYPE_U16);
	t.count = 4;
	ASSERT_EQ(elk_client_read(c, &t, v), ELK_OK);
	ASSERT_EQ(v[0].value.as_u16, 1);
	ASSERT_EQ(v[1].value.as_u16, 0x1170);
	t = target(ELK_MODBUS_COIL, 8, ELK_TYPE_BOOL);
	t.count = 2;
	v[0] = (elk_value_t)ELK_BOOL(true);
	v[1] = (elk_value_t)ELK_BOOL(false);
	ASSERT_EQ(elk_client_write(c, &t, v), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &v[2]), ELK_OK);
	ASSERT_EQ(v[2].value.as_bool);
	ASSERT_EQ(!v[3].value.as_bool);

	/* Refused before anything is sent: too many for one request, a string block, a bad write. */
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_U16);
	t.count = 126;
	ASSERT_EQ(elk_client_read(c, &t, big), ELK_ERR_INVALID);
	t.count = 124;
	ASSERT_EQ(elk_client_write(c, &t, big), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_U64);
	t.count = 32;
	ASSERT_EQ(elk_client_read(c, &t, big), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 119, ELK_TYPE_STRING);
	t.length = 4;
	t.count = 2;
	ASSERT_EQ(elk_client_read(c, &t, big), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_INPUT, 0, ELK_TYPE_U16);
	t.count = 2;
	ASSERT_EQ(elk_client_write(c, &t, big), ELK_ERR_INVALID);
}

TEST(ClientValueCallsRefuseWhatDoesNotFit)
{
	elk_client_t*	c;
	fx_t		fixture = { 0 };
	elk_value_t	v;
	elk_value_t	back;
	elk_target_t	t;

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);

	/* A value of another type than the target's is refused, not converted: nothing is sent. */
	t = target(ELK_MODBUS_HOLDING, 100, ELK_TYPE_S16);
	v = (elk_value_t)ELK_S32(1);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);
	v = (elk_value_t)ELK_BOOL(true);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);
	v = (elk_value_t)ELK_TEXT("1");
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_s16, -5);				/* still the configured value */
	/* A bit table takes a bool; a string takes text that fits. */
	t = target(ELK_MODBUS_COIL, 100, ELK_TYPE_BOOL);
	v = (elk_value_t)ELK_U16(1);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 119, ELK_TYPE_STRING);
	t.length = 4;
	v = (elk_value_t)ELK_TEXT("123456789");
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);

	/* Points the transport cannot reach, or whose type does not fit the table. */
	t = target(ELK_MODBUS_INPUT, 0, ELK_TYPE_U16);
	v = (elk_value_t)ELK_U16(1);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);	/* read-only table */
	t = target(ELK_MODBUS_DISCRETE, 0, ELK_TYPE_BOOL);
	v = (elk_value_t)ELK_BOOL(true);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_U16);			/* no device: no unit id to ask */
	t.device = (elk_id_t){ 0 };
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_ERR_INVALID);
	ASSERT(strstr(elk_client_last_error(c), "names no device") != NULL);
	t.device = ELK_MODBUS_UNIT(256);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_ERR_INVALID);
	t = (elk_target_t){ .ids = { ELK_MQTT("/a/b") }, .type = ELK_TYPE_U16 };	/* only an MQTT id, say */
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 100, (elk_value_type_t)(ELK_TYPE_S16 | ELK_RANGED));	/* a point's type, flag included */
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_OK);
	ASSERT_EQ(back.value.as_s16 != 0);
	t = target(ELK_MODBUS_HOLDING, 70000, ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 65535, ELK_TYPE_U32);			/* runs past the last address */
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_STRING);			/* length 0 */
	ASSERT_EQ(elk_client_read(c, &t, &back), ELK_ERR_INVALID);
	t = target(ELK_MODBUS_HOLDING, 0, ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(NULL, &t, &back), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_read(c, NULL, &back), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_read(c, &t, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_write(c, &t, NULL), ELK_ERR_INVALID);
}

TEST(ClientValueCallsReportExceptionsAndWorkInEveryFraming)
{
	elk_client_t*	c;
	fx_t		fixture = { 0 };
	elk_value_t	v;
	elk_target_t	t;

	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, ELK_TRANSPORT_RTU_TCP));
	c = client_for(&fixture, 0);
	DEFER(ts_defer_client_close, &c);
	t = target(ELK_MODBUS_HOLDING, 101, ELK_TYPE_U32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u32, 70000);
	t = target(ELK_MODBUS_HOLDING, 5000, ELK_TYPE_U16);		/* no such point: exception 02 */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_MODBUS_EXCEPTION);
	ASSERT_EQ(elk_modbus_last_exception(c), 2);
	t.device = ELK_MODBUS_UNIT(9);
	ASSERT_EQ(elk_client_read(c, &t, &v) != ELK_OK);	/* no such unit: no answer */
}
