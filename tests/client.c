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
	elk_endpoint_t*	endpoint;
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
	elk_request_t	r = { .unit = 1, .function_code = fc, .data = data, .data_len = data_len,
				      .reply = reply, .reply_cap = reply_cap, .reply_len = 99 };
	elk_result_t		err = elk_client_request(c, &r);

	*n = r.reply_len;
	return err;
}

static int
reverse_fn(void* user, elk_t* ctx, elk_device_id_t dev, uint8_t unit, uint8_t fc, const uint8_t* data, size_t len,
	   uint8_t* reply, size_t cap, size_t* reply_len)
{
	(void)ctx;
	(void)user; (void)dev; (void)unit; (void)fc;
	if (len > cap)
		return 3;
	for (size_t i = 0; i < len; i++)
		reply[i] = data[len - 1 - i];
	*reply_len = len;
	return 0;
}

static int
silent_fn(void* user, elk_t* ctx, elk_device_id_t dev, uint8_t unit, uint8_t fc, const uint8_t* data, size_t len,
	  uint8_t* reply, size_t cap, size_t* reply_len)
{
	(void)ctx;
	(void)dev; (void)unit; (void)fc; (void)data; (void)len; (void)reply; (void)cap; (void)reply_len;
	atomic_fetch_add(&((fx_t*)user)->silent_hits, 1);
	return ELK_FUNCTION_NO_RESPONSE;
}

static int
refusing_fn(void* user, elk_t* ctx, elk_device_id_t dev, uint8_t unit, uint8_t fc, const uint8_t* data, size_t len,
	    uint8_t* reply, size_t cap, size_t* reply_len)
{
	(void)ctx;
	(void)user; (void)dev; (void)unit; (void)fc; (void)data; (void)len; (void)reply; (void)cap; (void)reply_len;
	return 5;
}

static void*
server_thread(void* arg)
{
	fx_t* fx = arg;

	while (!atomic_load(&fx->stop))
		(void)elk_endpoint_step(fx->endpoint, 5);
	return NULL;
}

static bool
server_up(fx_t* fx)
{
	elk_endpoint_options_t o = elk_endpoint_options_defaults();

	o.id   = "ep";
	o.transport = fx->transport;
	o.port = fx->port;
	elk_endpoint_create(fx->ctx, &o, &fx->endpoint);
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
	elk_endpoint_close(fx->endpoint);
	fx->endpoint = NULL;
}

/* One device (unit 1) with holding 0-9 = 100+i, input 0-3 = 200+i, coils 0-15 (odd on) and
 * discrete inputs 0-7 (even on), plus the three function codes above. */
static bool
fx_start(fx_t* fx, elk_transport_t mode)
{
	elk_device_id_t dev;

	memset(fx, 0, sizeof(*fx));
	fx->transport = mode;
	fx->port = ts_free_port();
	elk_create(&fx->ctx);
	if (!fx->ctx || fx->port == 0)
		return false;
	elk_add_device(fx->ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "client-test", &dev);
	if (dev.index == ELK_DEVICE_NONE.index)
		return false;
	if (elk_device_add_endpoint(fx->ctx, dev, "ep") != ELK_OK)
		return false;
	if (!ts_add_u16_points(fx->ctx, dev, ELK_HOLDING, 40, 100))
		return false;
	if (!ts_add_u16_points(fx->ctx, dev, ELK_INPUT, 4, 200))
		return false;
	for (uint32_t i = 0; i < COIL_COUNT; i++)
	{
		elk_point_t p = { .id.modbus.space = ELK_COIL, .id.modbus.address = i, .type = ELK_TYPE_BOOL, .value = i & 1, .readable = true };

		if (elk_device_add_point(fx->ctx, dev, &p) != ELK_OK)
			return false;
	}
	for (uint32_t i = 0; i < 8; i++)
	{
		elk_point_t p = { .id.modbus.space = ELK_DISCRETE, .id.modbus.address = i, .type = ELK_TYPE_BOOL, .value = !(i & 1), .readable = true };

		if (elk_device_add_point(fx->ctx, dev, &p) != ELK_OK)
			return false;
	}
	return elk_device_add_function_code(fx->ctx, dev, CUSTOM_FC, reverse_fn, fx) == ELK_OK &&
	       elk_device_add_function_code(fx->ctx, dev, SILENT_FC, silent_fn, fx) == ELK_OK &&
	       elk_device_add_function_code(fx->ctx, dev, REFUSING_FC, refusing_fn, fx) == ELK_OK &&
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
	elk_client_options_t o      = elk_client_options_defaults();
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

	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 5, regs), ELK_OK);
	for (int i = 0; i < 5; i++)
		ASSERT_EQ(regs[i], 100 + i);
	ASSERT_EQ(elk_client_read_input_registers(c, 1, 1, 3, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 201 && regs[1] == 202 && regs[2] == 203);
	ASSERT_EQ(elk_client_read_coils(c, 1, 0, COIL_COUNT, bits), ELK_OK);
	for (int i = 0; i < COIL_COUNT; i++)
		ASSERT_EQ(bits[i], (i & 1));
	ASSERT_EQ(elk_client_read_discrete_inputs(c, 1, 0, 8, bits), ELK_OK);
	for (int i = 0; i < 8; i++)
		ASSERT_EQ(bits[i], !(i & 1));

	ASSERT_EQ(elk_client_write_coil(c, 1, 0, true), ELK_OK);
	ASSERT_EQ(elk_client_read_coils(c, 1, 0, 2, bits), ELK_OK);
	ASSERT_EQ(bits[0] == 1 && bits[1] == 1);
	ASSERT_EQ(elk_client_write_register(c, 1, 0, 0xBEEF), ELK_OK);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 0xBEEF);

	{
		uint8_t on[11] = { 1, 0, 1, 1, 0, 0, 0, 1, 1, 1, 0 };

		ASSERT_EQ(elk_client_write_coils(c, 1, 2, 11, on), ELK_OK);
		ASSERT_EQ(elk_client_read_coils(c, 1, 2, 11, bits), ELK_OK);
		ASSERT_EQ(bits, on, 11);
	}
	{
		uint16_t w[3] = { 11, 22, 33 };

		ASSERT_EQ(elk_client_write_registers(c, 1, 10, 3, w), ELK_OK);
		ASSERT_EQ(elk_client_read_holding_registers(c, 1, 10, 3, regs), ELK_OK);
		ASSERT_EQ(regs, w, sizeof(w));
	}
	ASSERT_EQ(elk_client_write_register(c, 1, 20, 0x00F0), ELK_OK);
	ASSERT_EQ(elk_client_mask_write_register(c, 1, 20, 0x00FF, 0x0F00), ELK_OK);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 20, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 0x0FF0);
	{
		uint16_t w[2] = { 7, 8 };

		ASSERT_EQ(elk_client_read_write_registers(c, 1, 30, 2, back, 30, 2, w), ELK_OK);
		ASSERT_EQ(back[0] == 7 && back[1] == 8);
	}

	ASSERT_EQ(elk_client_read_device_identification(c, 1, 1, 0, ids, sizeof(ids), &ids_len, NULL), ELK_OK);
	ASSERT_EQ(ids_len >= 3 && ids[0] == 0);

	{
		uint8_t data[3] = { 1, 2, 3 };

		ASSERT_EQ(ask(c, CUSTOM_FC, data, 3, reply, sizeof(reply), &n), ELK_OK);
		ASSERT_EQ(n == 3 && reply[0] == 3 && reply[1] == 2 && reply[2] == 1);
	}
}

TEST(ClientOptionsAndOpenErrors)
{
	elk_client_options_t o = elk_client_options_defaults();

	ASSERT_EQ(o.transport == ELK_TRANSPORT_TCP && o.port == 1502 && strcmp(o.address, "127.0.0.1") == 0);
	ASSERT_EQ(o.timeout_ms == 1000 && o.retries == 0 && o.data_bits == 8 && o.stop_bits == 1);
	ASSERT_EQ(o.byte_timeout_ms == 0 && !o.tls_enabled && o.tls_verify && o.tls_ca_file == NULL);

	ASSERT_EQ(elk_client_open(NULL, &(elk_client_t*){ NULL }) != ELK_OK);
	ASSERT_EQ(strlen(elk_last_error(NULL)) > 0);

	o.address = "not an ip!";
	ASSERT_EQ(elk_client_open(&o, &(elk_client_t*){ NULL }) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(NULL), "not an ip!") != NULL);
	o.address = "127.0.0.1";

	o.port = 0;
	ASSERT_EQ(elk_client_open(&o, &(elk_client_t*){ NULL }) != ELK_OK);
	o.port = 1502;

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
		ASSERT_EQ(elk_client_last_exception(c), 0);
	}
	elk_client_close(NULL);
}

TEST(ClientArgumentChecks)
{
	elk_client_options_t o = elk_client_options_defaults();
	elk_client_t*	c = NULL;
	uint16_t		regs[200];
	uint8_t			bits[2100];
	size_t			n = 7;

	elk_client_open(&o, &c);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 0, regs), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 126, regs), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_read_holding_registers(c, 0, 0, 1, regs), ELK_ERR_INVALID);
	ASSERT_EQ(strlen(elk_client_last_error(c)) > 0);
	ASSERT_EQ(elk_client_read_coils(c, 1, 0, 2001, bits), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_write_registers(c, 1, 0, 124, regs), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_write_coils(c, 1, 0, 1969, bits), ELK_ERR_INVALID);
	ASSERT_EQ(ask(c, 0, NULL, 0, NULL, 0, &n), ELK_ERR_INVALID);
	ASSERT_EQ(n, 0);
	ASSERT_EQ(elk_client_request(c, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_read_coils(NULL, 1, 0, 1, bits), ELK_ERR_INVALID);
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
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 5000, 1, regs), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_last_exception(c), 2);
	ASSERT_EQ(strstr(elk_client_last_error(c), "exception 0x02") != NULL);
	/* an exception is an answer: the connection stays usable */
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 1, 1, regs) == ELK_OK && regs[0] == 101);
	ASSERT_EQ(elk_client_write_register(c, 1, 5000, 1), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_read_holding_registers(c, 9, 0, 1, regs), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_last_exception(c), 11);	/* unknown unit: gateway target */
	ASSERT_EQ(ask(c, 0x7F, NULL, 0, reply, sizeof(reply), &n), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_last_exception(c) == 1 && n == 0);
	ASSERT_EQ(ask(c, REFUSING_FC, NULL, 0, reply, sizeof(reply), &n), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_last_exception(c), 5);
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
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 2, 1, regs) == ELK_OK && regs[0] == 102);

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
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 3, 1, regs) == ELK_OK && regs[0] == 103);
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
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs), ELK_OK);

	server_down(&fixture);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_IO);
	ASSERT_EQ(strlen(elk_client_last_error(c)) > 0);
	/* nobody listens: connecting fails too, and says so */
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_IO);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "connect") != NULL);

	ASSERT_EQ(server_up(&fixture));
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 4, 1, regs) == ELK_OK && regs[0] == 104);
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
	ASSERT_EQ(elk_client_write_register(c, 0, 0, 1), ELK_OK);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs) == ELK_OK && regs[0] == 100);
}

/* A client over a serial line: the endpoint's PTY slave is a device path. */
static void
serial_round_trip(elk_transport_t server_mode, elk_transport_t client_mode)
{
	elk_t*		ctx = NULL;
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_point_t		p = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = 0, .type = ELK_TYPE_U16, .value = 4242, .readable = true };
	elk_endpoint_options_t so = elk_endpoint_options_defaults();
	elk_client_options_t co = elk_client_options_defaults();
	elk_client_t*	c = NULL;
	uint16_t		regs[2];
	uint16_t		w = 77;
	fx_t			fixture = { 0 };

	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	fixture.ctx = ctx;
	DEFER(fx_stop, &fixture);
	elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "serial", &dev);
	ASSERT_EQ(dev.index != ELK_DEVICE_NONE.index);
	ASSERT_EQ(elk_device_add_endpoint(ctx, dev, "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, dev, &p), ELK_OK);
	p.id.modbus.address = 1;
	ASSERT_EQ(elk_device_add_point(ctx, dev, &p), ELK_OK);
	so.transport    = server_mode;
	so.id      = "ep";
	elk_endpoint_create(ctx, &so, &fixture.endpoint);
	ASSERT_EQ(fixture.endpoint != NULL);
	atomic_store(&fixture.stop, false);
	fixture.serving = pthread_create(&fixture.thread, NULL, server_thread, &fixture) == 0;
	ASSERT_EQ(fixture.serving);

	co.transport       = client_mode;
	co.path       = elk_endpoint_pty_name(fixture.endpoint);
	co.timeout_ms = 2000;
	elk_client_open(&co, &c);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 2, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 4242 && regs[1] == 4242);
	ASSERT_EQ(elk_client_write_registers(c, 1, 1, 1, &w), ELK_OK);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 2, regs) == ELK_OK && regs[1] == 77);
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 900, 1, regs), ELK_ERR_EXCEPTION);
	ASSERT_EQ(elk_client_last_exception(c), 2);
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
	elk_client_options_t o = elk_client_options_defaults();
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
	ASSERT_EQ(elk_client_read_holding_registers(a, 1, 6, 1, x) == ELK_OK && x[0] == 106);
	ASSERT_EQ(elk_client_read_holding_registers(b, 1, 7, 1, y) == ELK_OK && y[0] == 107);
	ASSERT_EQ(elk_client_read_holding_registers(a, 1, 6, 1, x), ELK_OK);
}
