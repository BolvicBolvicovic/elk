/* The typed client calls of the remaining function codes, byte timeouts, host names and TLS,
 * against a library endpoint on its own thread, plus a raw socket endpoint for replies the library
 * never sends (malformed ones, stalls). */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define TLS_CA		"tests/tls/ca.pem"
#define TLS_CERT	"tests/tls/server.pem"
#define TLS_KEY		"tests/tls/server.key"
#define TLS_CLIENT_CERT	"tests/tls/client.pem"
#define TLS_CLIENT_KEY	"tests/tls/client.key"

typedef struct fx_t fx_t;
typedef struct raw_t raw_t;

struct fx_t
{
	elk_t*		ctx;
	const char*	endpoint;
	transport_t		transport;
	u16			port;
	bool			tls;		/* serve TLS with client certificates required */
	pthread_t		thread;
	bool			serving;
	atomic_bool		stop;
	elk_client_t*	client;		/* client_for(); closed by fx_stop() */
};

/* An endpoint that answers each MBAP request with the next canned PDU, optionally slowly. */
struct raw_t
{
	int		listener;
	u16		port;
	pthread_t	thread;
	bool		started;
	elk_client_t* client;	/* closed by raw_stop(), before the thread is joined */
	u8		pdus[8][260];
	u32		lens[8];
	u32		count;
	u32		first_delay_ms;	/* before the first byte of the first reply */
	u32		split_at;	/* bytes of the first reply sent before the stall; 0 = no stall */
	u32		stall_ms;
};

static void*
server_thread(void* arg)
{
	fx_t* fx = arg;

	while (!atomic_load(&fx->stop))
		(void)elk_step(fx->ctx, 5);
	return NULL;
}

/* The options of the fixture's endpoint "ep": its mode, port and, for `tls`, the test certificates. */
static elk_endpoint_t
server_options(const fx_t* fx)
{
	elk_endpoint_t o = { 0 };

	o.name   = "ep";
	ts_endpoint_transport(&o, fx->transport);
	o.link.tcp.port = fx->port;
	if (fx->tls)
	{
		o.link.tcp.tls.enabled                    = true;
		o.link.tcp.tls.certificate                = TLS_CERT;
		o.link.tcp.tls.private_key                = TLS_KEY;
		o.link.tcp.tls.ca_certificate             = TLS_CA;
		o.link.tcp.tls.optional_client_certificate = false;
	}
	return o;
}

/* Starts the thread that steps the context built by fx_start(). */
static bool
server_up(fx_t* fx)
{
	fx->endpoint = ts_last_endpoint(fx->ctx);
	if (!fx->endpoint)
		return false;
	atomic_store(&fx->stop, false);
	fx->serving = pthread_create(&fx->thread, NULL, server_thread, fx) == 0;
	return fx->serving;
}

/* Unit 1: holding 0-9 = 100+i, file 1 records 0-4 = 10..14, FIFO 100 = {0x1234, 0x5678, 42},
 * CANopen object node 5, index 0x2000, subindex 0 of 4 bytes. */
static bool
fx_start(fx_t* fx, transport_t mode, bool tls)
{
	const uint16_t		file[5]  = { 10, 11, 12, 13, 14 };
	const uint16_t		fifo[3]  = { 0x1234, 0x5678, 42 };
	const uint8_t		obj[4]   = { 0xDE, 0xAD, 0xBE, 0xEF };

	memset(fx, 0, sizeof(*fx));
	fx->transport = mode;
	fx->tls  = tls;
	fx->port = ts_free_port();
	static const char* const	endpoints[] = { "ep" };
	const elk_modbus_file_record_t	files[] = { { .file = 1, .record = 0, .count = 5, .values = file } };
	const elk_modbus_fifo_t		fifos[] = { { .address = 100, .count = 3, .values = fifo } };
	const elk_modbus_canopen_object_t objects[] = { { .node = 5, .index = 0x2000, .subindex = 0, .size = 4, .data = obj } };
	elk_point_t			points[10];
	char				names[10][24];

	if (fx->port == 0)
		return false;
	ts_fill_u16_points(points, names, ELK_MODBUS_HOLDING, 10, 100);
	elk_endpoint_t		server = server_options(fx);

	if (elk_build(&(elk_options_t){ .devices = &(elk_device_t){ .name = "calls", .ids = { ELK_MODBUS_UNIT(1) },
						.points = points, .point_count = 10, .endpoints = endpoints, .endpoint_count = 1,
						.modbus = { .file_records = files, .file_record_count = 1, .fifos = fifos, .fifo_count = 1,
							    .canopen_objects = objects, .canopen_object_count = 1 } },
				       .device_count = 1, .endpoints = &server, .endpoint_count = 1 }, &fx->ctx) != ELK_OK)
		return false;
	return server_up(fx);
}

/* Stops the endpoint and destroys the context; safe to call twice and on a half-started fixture. */
static void
fx_stop(void* arg)
{
	fx_t* fx = arg;

	if (fx->client)
		elk_client_close(fx->client);
	fx->client = NULL;
	if (fx->serving)
	{
		atomic_store(&fx->stop, true);
		pthread_join(fx->thread, NULL);
		fx->serving = false;
	}
	if (fx->endpoint)
		elk_remove_endpoint(fx->ctx, fx->endpoint);
	fx->endpoint = NULL;
	if (fx->ctx)
		elk_destroy(fx->ctx);
	fx->ctx = NULL;
}

static elk_client_t*
client_for(fx_t* fx)
{
	elk_client_options_t o = { 0 };

	ts_client_transport(&o, fx->transport);
	o.link.tcp.port       = fx->port;
	o.timeout_ms = 1000;
	elk_client_open(&o, &fx->client);
	return fx->client;
}

/* Each of the calls, in whatever framing the client uses. */
static void
exercise_remaining_calls(elk_client_t* c)
{
	uint8_t		status8 = 99;
	uint16_t	status = 1;
	uint16_t	count = 0;
	uint16_t	messages = 0;
	uint8_t		buf[260];
	size_t		n = 0;

	ASSERT_EQ(ts_modbus_read_exception_status(c, 1, &status8) == ELK_OK && status8 == 0);

	{
		const uint8_t	echo[6] = { 0xAB, 0xCD, 0xEF, 0x01, 0x23, 0x45 };

		/* Sub-function 0 echoes data of any length (the stream framer must not assume 2). */
		ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0x0000, echo, sizeof(echo), buf, sizeof(buf), &n), ELK_OK);
		ASSERT_EQ(n == sizeof(echo) && memcmp(buf, echo, n) == 0);
		ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0x000A, (const uint8_t[]){ 0, 0 }, 2, buf, sizeof(buf), &n), ELK_OK);
		ASSERT_EQ(n == 2 && buf[0] == 0 && buf[1] == 0);
		ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0x000B, (const uint8_t[]){ 0, 0 }, 2, buf, sizeof(buf), &n),
			  ELK_OK);
		ASSERT_EQ(n, 2);
		ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0x0003, (const uint8_t[]){ 0x0A, 0 }, 2, buf, sizeof(buf), &n),
			  ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(elk_modbus_last_exception(c), 3);
	}

	ASSERT_EQ(ts_modbus_get_comm_event_counter(c, 1, &status, &count) == ELK_OK && status == 0);
	ASSERT_EQ(ts_modbus_get_comm_event_log(c, 1, &status, &count, &messages, buf, 64, &n), ELK_OK);
	ASSERT_EQ(status == 0 && n == 0 && messages >= 1);

	ASSERT_EQ(ts_modbus_report_server_id(c, 1, buf, sizeof(buf), &n), ELK_OK);
	ASSERT_EQ(n == 2 && buf[0] == 0 && buf[1] == 0xFF);

	{
		uint16_t		a[2] = { 0, 0 };
		uint16_t		b[1] = { 0 };
		elk_modbus_client_file_record_t two[2] = { { .file = 1, .record = 0, .count = 2, .values = a },
						       { .file = 1, .record = 4, .count = 1, .values = b } };

		ASSERT_EQ(ts_modbus_read_file_records(c, 1, two, 2), ELK_OK);
		ASSERT_EQ(a[0] == 10 && a[1] == 11 && b[0] == 14);

		a[0] = 0xAAAA;
		a[1] = 0xBBBB;
		ASSERT_EQ(ts_modbus_write_file_records(c, 1, &two[0], 1), ELK_OK);
		a[0] = a[1] = 0;
		ASSERT_EQ(ts_modbus_read_file_records(c, 1, &two[0], 1), ELK_OK);
		ASSERT_EQ(a[0] == 0xAAAA && a[1] == 0xBBBB);

		two[1].file = 9;	/* not configured */
		ASSERT_EQ(ts_modbus_read_file_records(c, 1, two, 2), ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(elk_modbus_last_exception(c), 2);
		ASSERT_EQ(ts_modbus_write_file_records(c, 1, &two[1], 1), ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(elk_modbus_last_exception(c), 2);
	}

	{
		uint16_t v[31];

		ASSERT_EQ(ts_modbus_read_fifo(c, 1, 100, v, 31, &n), ELK_OK);
		ASSERT_EQ(n == 3 && v[0] == 0x1234 && v[1] == 0x5678 && v[2] == 42);
		ASSERT_EQ(ts_modbus_read_fifo(c, 1, 101, v, 31, &n), ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(elk_modbus_last_exception(c), 2);
		ASSERT_EQ(ts_modbus_read_fifo(c, 1, 100, v, 2, &n), ELK_ERR_FRAME);
	}

	{
		/* read 4 bytes of node 5, index 0x2000:0 from offset 0 */
		const uint8_t	read[]  = { 0x00, 0x00, 0x05, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04 };
		const uint8_t	write[] = { 0x01, 0x00, 0x05, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x02, 0x11, 0x22 };
		const uint8_t	absent[] = { 0x00, 0x00, 0x06, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x04 };
		uint8_t		reply[260];

		ASSERT_EQ(ts_modbus_canopen_request(c, 1, read, sizeof(read), reply, sizeof(reply), &n), ELK_OK);
		ASSERT_EQ(n == 14 && reply[0] == 0x00 && reply[2] == 0x05 && memcmp(reply + 10, "\xDE\xAD\xBE\xEF", 4) == 0);
		ASSERT_EQ(ts_modbus_canopen_request(c, 1, write, sizeof(write), reply, sizeof(reply), &n), ELK_OK);
		ASSERT_EQ(n == 10 && reply[0] == 0x01);
		ASSERT_EQ(ts_modbus_canopen_request(c, 1, read, sizeof(read), reply, sizeof(reply), &n),
			  ELK_OK);
		ASSERT_EQ(reply + 10, "\x11\x22\xBE\xEF", 4);

		/* A CANopen failure is AB FF len 0D CE <code, little endian>: code 0xFFFF000B. */
		ASSERT_EQ(ts_modbus_canopen_request(c, 1, absent, sizeof(absent), reply, sizeof(reply), &n),
			  ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(elk_modbus_last_exception(c), 0xFF);
		ASSERT_EQ(n == 9 && reply[0] == 0xFF && reply[3] == 0x0D && reply[4] == 0xCE);
		ASSERT_EQ(reply + 5, "\x0B\x00\xFF\xFF", 4);
	}

	{
		uint8_t level = 0;

		ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 4, 0, buf, sizeof(buf), &n, &level), ELK_OK);
		ASSERT_EQ(n == 5 && buf[0] == 0 && buf[1] == 3 && memcmp(buf + 2, "elk", 3) == 0 && level == 0x81);
		ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 3, 0, buf, sizeof(buf), &n, NULL), ELK_OK);
		ASSERT_EQ(n >= 3 && buf[0] == 0);
		ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 4, 0x90, buf, sizeof(buf), &n, NULL),
			  ELK_ERR_MODBUS_EXCEPTION);
		ASSERT_EQ(elk_modbus_last_exception(c), 2);
	}
}

TEST(ClientRemainingCallsOverNetworkModes)
{
	static const transport_t modes[] = { XPORT_TCP, XPORT_UDP, XPORT_RTU_TCP,
					       XPORT_ASCII_TCP, XPORT_RTU_UDP,
					       XPORT_ASCII_UDP };

	for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
	{
		elk_client_t*	c;
		fx_t			fixture = { 0 };
		char			label[32];

		DEFER(fx_stop, &fixture);
		snprintf(label, sizeof(label), "mode %d", (int)modes[i]);
		test_case = label;
		ASSERT_EQ(fx_start(&fixture, modes[i], false));
		c = client_for(&fixture);
		ASSERT_EQ(c != NULL);
		exercise_remaining_calls(c);
	}
	test_case = 0;
}

TEST(ClientRemainingCallsArgumentChecks)
{
	elk_client_options_t o = { 0 };
	elk_client_t*	c = NULL;
	uint8_t			buf[300];
	uint16_t		v[40];
	size_t			n = 0;
	uint8_t			status8;
	uint16_t		a, b, d;

	elk_client_open(&o, &c);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	{
		elk_modbus_request_t request = { .unit = 1, .kind = (elk_modbus_request_kind_t)99 };
		ASSERT_EQ(elk_modbus_request(c, &request), ELK_ERR_INVALID);
		ASSERT_EQ(elk_modbus_request(c, NULL), ELK_ERR_INVALID);
		ASSERT_EQ(elk_modbus_request(NULL, &request), ELK_ERR_INVALID);
	}
	ASSERT_EQ(ts_modbus_read_exception_status(c, 0, &status8), ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0, buf, 251, buf, 4, &n), ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0, NULL, 2, buf, 4, &n), ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_get_comm_event_log(c, 0, &a, &b, &d, buf, 64, &n),
		  ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_canopen_request(c, 1, buf, 0, buf, 4, &n), ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_canopen_request(c, 1, buf, 252, buf, 4, &n), ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 0, 0, buf, 4, &n, NULL),
		  ELK_ERR_INVALID);
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 5, 0, buf, 4, &n, NULL),
		  ELK_ERR_INVALID);

	{
		elk_modbus_client_file_record_t ok   = { .file = 1, .record = 0, .count = 2, .values = v };
		elk_modbus_client_file_record_t bad[] = {
			{ .file = 0, .record = 0, .count = 1, .values = v },
			{ .file = 1, .record = 10000, .count = 1, .values = v },
			{ .file = 1, .record = 9999, .count = 2, .values = v },
			{ .file = 1, .record = 0, .count = 0, .values = v },
			{ .file = 1, .record = 0, .count = 1, .values = NULL },
		};
		uint16_t		    wide[100] = { 0 };
		elk_modbus_client_file_record_t big[2] = { { .file = 1, .record = 0, .count = 100, .values = wide },
						       { .file = 1, .record = 200, .count = 100, .values = wide } };

		ASSERT_EQ(ts_modbus_read_file_records(c, 1, &ok, 0), ELK_ERR_INVALID);
		ASSERT_EQ(ts_modbus_read_file_records(c, 1, NULL, 1), ELK_ERR_INVALID);
		ASSERT_EQ(ts_modbus_read_file_records(c, 1, &ok, 36), ELK_ERR_INVALID);
		ASSERT_EQ(ts_modbus_write_file_records(c, 1, &ok, 0), ELK_ERR_INVALID);
		for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++)
		{
			ASSERT_EQ(ts_modbus_read_file_records(c, 1, &bad[i], 1),
				  ELK_ERR_INVALID);
			ASSERT_EQ(ts_modbus_write_file_records(c, 1, &bad[i], 1),
				  ELK_ERR_INVALID);
		}
		/* 2 x (7 + 200) bytes do not fit one request */
		ASSERT_EQ(ts_modbus_write_file_records(c, 1, big, 2), ELK_ERR_INVALID);
	}
}

/* ---- raw endpoint ---- */

static bool
read_full(int fd, u8* buf, u32 len)
{
	u32 got = 0;

	while (got < len)
	{
		ssize_t n = recv(fd, buf + got, len - got, 0);

		if (n <= 0)
			return false;
		got += (u32)n;
	}
	return true;
}

static void*
raw_thread(void* arg)
{
	raw_t*	r = arg;
	int	fd = accept(r->listener, NULL, NULL);

	if (fd < 0)
		return NULL;
	for (u32 i = 0; i < r->count; i++)
	{
		u8	head[7];
		u8	rest[260];
		u8	frame[7 + 260];
		u32	len = r->lens[i];

		if (!read_full(fd, head, sizeof(head)))
			break;
		if (!read_full(fd, rest, (u32)((head[4] << 8) | head[5]) - 1))
			break;
		memcpy(frame, head, 4);
		frame[4] = (u8)((len + 1) >> 8);
		frame[5] = (u8)(len + 1);
		frame[6] = head[6];
		memcpy(frame + 7, r->pdus[i], len);
		if (i == 0 && r->first_delay_ms)
			usleep(r->first_delay_ms * 1000);
		if (i == 0 && r->split_at)
		{
			send(fd, frame, r->split_at, MSG_NOSIGNAL);
			usleep(r->stall_ms * 1000);
			send(fd, frame + r->split_at, 7 + len - r->split_at, MSG_NOSIGNAL);
		}
		else
			send(fd, frame, 7 + len, MSG_NOSIGNAL);
	}
	{
		u8 sink[16];

		/* Wait for the client to hang up so the replies are never cut short by a reset. */
		while (recv(fd, sink, sizeof(sink), 0) > 0)
			;
	}
	close(fd);
	return NULL;
}

static bool
raw_start(raw_t* r)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len  = sizeof(addr);

	r->listener = socket(AF_INET, SOCK_STREAM, 0);
	if (r->listener < 0 ||
	    bind(r->listener, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
	    listen(r->listener, 1) != 0 ||
	    getsockname(r->listener, (struct sockaddr*)&addr, &len) != 0)
		return false;
	r->port = ntohs(addr.sin_port);
	r->started = pthread_create(&r->thread, NULL, raw_thread, r) == 0;
	return r->started;
}

/* Closes the client, ends the thread and the listener, then clears *r; safe to call twice and on a
 * raw_t that never started. */
static void
raw_stop(void* arg)
{
	raw_t* r = arg;

	if (r->client)
		elk_client_close(r->client);
	if (r->started)
	{
		shutdown(r->listener, SHUT_RDWR);	/* wakes accept() when no client ever came */
		pthread_join(r->thread, NULL);
	}
	if (r->listener > 0)
		close(r->listener);
	memset(r, 0, sizeof(*r));
}

static void
raw_reply(raw_t* r, const u8* pdu, u32 len)
{
	memcpy(r->pdus[r->count], pdu, len);
	r->lens[r->count++] = len;
}

static elk_client_t*
raw_client(raw_t* r, uint32_t timeout_ms, uint32_t byte_timeout_ms)
{
	elk_client_options_t o = { 0 };

	o.link.tcp.port            = r->port;
	o.timeout_ms      = timeout_ms;
	o.byte_timeout_ms = byte_timeout_ms;
	elk_client_open(&o, &r->client);
	return r->client;
}

TEST(ClientRepliesAreValidatedStrictly)
{
	static const u8 bad_status[] = { 0x07, 0x01, 0x02 };
	static const u8 bad_diag_sub[] = { 0x08, 0x00, 0x01, 0x00, 0x00 };
	static const u8 bad_diag_len[] = { 0x08, 0x00, 0x0A, 0x00 };
	static const u8 bad_counter[] = { 0x0B, 0x00, 0x00, 0x00 };
	static const u8 bad_log[] = { 0x0C, 0x08, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0xAA };
	static const u8 bad_server_id[] = { 0x11, 0x04, 0x00, 0xFF };
	static const u8 bad_file_type[] = { 0x14, 0x04, 0x03, 0x07, 0x00, 0x01 };
	static const u8 bad_file_len[] = { 0x14, 0x05, 0x04, 0x06, 0x00, 0x01, 0x00 };
	static const u8 bad_fifo[] = { 0x18, 0x00, 0x08, 0x00, 0x01, 0x00, 0x01 };
	static const u8 bad_canopen[] = { 0x2B, 0x0D, 0x09, 0x00, 0x05, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	static const u8 more_stuck[] = { 0x2B, 0x0E, 0x01, 0x81, 0xFF, 0x00, 0x01, 0x00, 0x01, 'a' };
	static const u8 bad_objects[] = { 0x2B, 0x0E, 0x01, 0x81, 0x00, 0x00, 0x02, 0x00, 0x01, 'a' };
	elk_client_t* c;
	uint8_t		status8 = 0;
	uint8_t		buf[64];
	uint16_t	w[8];
	uint16_t	x, y, z;
	size_t		n = 0;
	elk_modbus_client_file_record_t rec = { .file = 1, .record = 0, .count = 1, .values = w };
	const uint8_t	canopen[] = { 0x00, 0x00, 0x05, 0x20, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };

	raw_t			raw = { 0 };
	DEFER(raw_stop, &raw);
	raw_reply(&raw, bad_status, sizeof(bad_status));
	raw_reply(&raw, bad_diag_sub, sizeof(bad_diag_sub));
	raw_reply(&raw, bad_diag_len, sizeof(bad_diag_len));
	raw_reply(&raw, bad_counter, sizeof(bad_counter));
	raw_reply(&raw, bad_log, sizeof(bad_log));
	raw_reply(&raw, bad_server_id, sizeof(bad_server_id));
	raw_reply(&raw, bad_file_type, sizeof(bad_file_type));
	raw_reply(&raw, bad_file_len, sizeof(bad_file_len));
	ASSERT_EQ(raw_start(&raw));
	c = raw_client(&raw, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_modbus_read_exception_status(c, 1, &status8), ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0x000A, (const uint8_t[]){ 0, 0 }, 2, buf, sizeof(buf), &n),
		  ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_diagnostics(c, 1, 0x000A, (const uint8_t[]){ 0, 0 }, 2, buf, sizeof(buf), &n),
		  ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_get_comm_event_counter(c, 1, &x, &y), ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_get_comm_event_log(c, 1, &x, &y, &z, buf, 64, &n),
		  ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_report_server_id(c, 1, buf, sizeof(buf), &n), ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_read_file_records(c, 1, &rec, 1), ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_read_file_records(c, 1, &rec, 1), ELK_ERR_FRAME);
	raw_stop(&raw);

	raw_reply(&raw, bad_fifo, sizeof(bad_fifo));
	raw_reply(&raw, bad_canopen, sizeof(bad_canopen));
	raw_reply(&raw, more_stuck, sizeof(more_stuck));
	raw_reply(&raw, more_stuck, sizeof(more_stuck));
	raw_reply(&raw, bad_objects, sizeof(bad_objects));
	ASSERT_EQ(raw_start(&raw));
	c = raw_client(&raw, 1000, 0);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_modbus_read_fifo(c, 1, 100, w, 8, &n), ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_canopen_request(c, 1, canopen, sizeof(canopen), buf, sizeof(buf), &n),
		  ELK_ERR_FRAME);
	/* "more follows" pointing at an object not after the last one is a loop */
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 1, 0, buf, sizeof(buf), &n, NULL),
		  ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 4, 0, buf, sizeof(buf), &n, NULL),
		  ELK_ERR_FRAME);
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 1, 0, buf, sizeof(buf), &n, NULL),
		  ELK_ERR_FRAME);
	raw_stop(&raw);
}

/* ---- byte timeout ---- */

TEST(ClientByteTimeout)
{
	static const u8 reply[] = { 0x03, 0x02, 0x00, 0x2A };
	elk_client_t* c;
	uint16_t	v = 0;
	u64		start;

	raw_t			raw = { 0 };
	DEFER(raw_stop, &raw);
	/* A gap inside the reply longer than the byte timeout fails at once, well before timeout_ms. */
	raw_reply(&raw, reply, sizeof(reply));
	raw.split_at = 9;
	raw.stall_ms = 600;
	ASSERT_EQ(raw_start(&raw));
	c = raw_client(&raw, 3000, 100);
	ASSERT_EQ(c != NULL);
	start = os_now_ms();
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v), ELK_ERR_TIMEOUT);
	ASSERT_EQ(os_now_ms() - start < 450);
	ASSERT_EQ(strstr(elk_client_last_error(c), "stalled") != NULL);
	raw_stop(&raw);

	/* Without it, or with a longer one, the slow reply is accepted. */
	for (uint32_t byte_timeout = 0; byte_timeout <= 1000; byte_timeout += 1000)
	{
		raw_reply(&raw, reply, sizeof(reply));
		raw.split_at = 9;
		raw.stall_ms = 200;
		ASSERT_EQ(raw_start(&raw));
		c = raw_client(&raw, 3000, byte_timeout);
		ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v) == ELK_OK && v == 0x2A);
		raw_stop(&raw);
	}

	/* The byte timeout only starts with the first byte: a late first byte is the overall timeout's. */
	raw_reply(&raw, reply, sizeof(reply));
	raw.first_delay_ms = 250;
	ASSERT_EQ(raw_start(&raw));
	c = raw_client(&raw, 3000, 50);
	v = 0;
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v) == ELK_OK && v == 0x2A);
	raw_stop(&raw);
}

/* ---- host names ---- */

TEST(ClientHostNames)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*	c = NULL;
	uint16_t		v = 0;

	fx_t			fixture = { 0 };
	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, XPORT_TCP, false));
	o.link.tcp.address    = "localhost";	/* may resolve to ::1 first: the next address is tried */
	o.link.tcp.port       = fixture.port;
	o.timeout_ms = 1000;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 3, 1, &v) == ELK_OK && v == 103);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 4, 1, &v) == ELK_OK && v == 104);

	o.link.tcp.address = "LocalHost";
	ts_defer_client_close(&c);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 3, 1, &v) == ELK_OK && v == 103);

	/* Resolution happens at connect time: opening a client for an unknown name works. */
	o.link.tcp.address = "no-such-host.invalid";
	ts_defer_client_close(&c);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(elk_client_connect(c), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "no-such-host.invalid") != NULL);

	o.link.tcp.address = "bad host!";
	ASSERT_EQ(elk_client_open(&o, &c) == ELK_ERR_INVALID && c == NULL);
	o.link.tcp.address = "";
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
}

/* ---- TLS ---- */

#if WITH_TLS

static elk_client_options_t
tls_options(const fx_t* fx)
{
	elk_client_options_t o = { 0 };

	o.link.tcp.port          = fx->port;
	o.link.tcp.tls.enabled   = true;
	o.link.tcp.tls.ca_certificate   = TLS_CA;
	o.link.tcp.tls.certificate = TLS_CLIENT_CERT;
	o.link.tcp.tls.private_key  = TLS_CLIENT_KEY;
	o.timeout_ms    = 2000;
	return o;
}

TEST(ClientTlsMutualAuthentication)
{
	elk_client_options_t	o;
	elk_client_t*	c = NULL;

	fx_t			fixture = { 0 };
	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, XPORT_TCP, true));
	o = tls_options(&fixture);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	exercise_remaining_calls(c);

	/* The certificate names 127.0.0.1 and localhost: both reach it, the name is checked. */
	o.link.tcp.address = "localhost";
	ts_defer_client_close(&c);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(elk_client_connect(c), ELK_OK);

	/* No key file: the key is looked for in the certificate file, which holds none. */
	o.link.tcp.address      = "127.0.0.1";
	o.link.tcp.tls.private_key = NULL;
	ASSERT_EQ(elk_client_open(&o, &c) != ELK_OK && c == NULL);
	ASSERT_EQ(strstr(elk_last_error(NULL), "TLS") != NULL);
}

TEST(ClientTlsRejectsWhatItCannotTrust)
{
	elk_client_options_t	o;
	elk_client_t*	c = NULL;
	uint16_t		v = 0;

	fx_t			fixture = { 0 };
	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, XPORT_TCP, true));

	/* A trust anchor that did not sign the endpoint certificate. */
	o = tls_options(&fixture);
	o.link.tcp.tls.ca_certificate = TLS_CLIENT_CERT;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "certificate verify failed") != NULL);

	/* A name the certificate does not carry. */
	o = tls_options(&fixture);
	o.link.tcp.tls.server_name = "wrong.example";
	ts_defer_client_close(&c);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "hostname mismatch") != NULL);

	/* ... which is fine when verification is off. */
	o.link.tcp.tls.insecure = true;
	ts_defer_client_close(&c);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v) == ELK_OK && v == 100);

	/* The endpoint requires a client certificate and this client has none. */
	o = tls_options(&fixture);
	o.link.tcp.tls.certificate = NULL;
	o.link.tcp.tls.private_key  = NULL;
	ts_defer_client_close(&c);
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, &v), ELK_ERR_IO);
	ASSERT_EQ(elk_client_last_error(c)[0] != '\0');

	/* Missing or invalid files fail the open. */
	o = tls_options(&fixture);
	o.link.tcp.tls.ca_certificate = "/nonexistent/ca.pem";
	ASSERT_EQ(elk_client_open(&o, &c) != ELK_OK && c == NULL);
	o = tls_options(&fixture);
	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MODBUS_RTU;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(NULL), "tcp link with mbap or mqtt") != NULL);
}

TEST(ClientTlsAgainstPlainServerFailsCleanly)
{
	elk_client_options_t	o;
	elk_client_t*	c = NULL;
	uint16_t		v = 0;
	elk_result_t		r;

	fx_t			fixture = { 0 };
	DEFER(fx_stop, &fixture);
	ASSERT_EQ(fx_start(&fixture, XPORT_TCP, false));
	o = tls_options(&fixture);
	o.timeout_ms = 500;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	r = ts_read_holding_registers(c, 1, 0, 1, &v);
	ASSERT_EQ(r == ELK_ERR_IO || r == ELK_ERR_TIMEOUT);
}

TEST(ClientTlsDefaultPort)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*	c = NULL;

	o.link.tcp.port        = 0;
	o.link.tcp.tls.enabled = true;
	o.link.tcp.tls.ca_certificate = TLS_CA;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
}

TEST(ProbeEchoesOverTls)
{
	fx_t			fixture = { 0 };
	elk_endpoint_t	o = { 0 };

	/* A TLS endpoint without client certificates: a real FC 08 echo over TLS. */
	DEFER(fx_stop, &fixture);
	fixture.port = ts_free_port();
	elk_create(&fixture.ctx);
	ASSERT_EQ(fixture.ctx != NULL);
	elk_add_device(fixture.ctx, &(elk_device_t){ .name = "probe", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_endpoint(fixture.ctx, "probe", "ep"), ELK_OK);
	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	o.name              = "ep";
	o.link.tcp.port            = fixture.port;
	o.link.tcp.tls.enabled     = true;
	o.link.tcp.tls.certificate = TLS_CERT;
	o.link.tcp.tls.private_key = TLS_KEY;
	o.link.tcp.tls.optional_client_certificate = true;
	ts_endpoint_create(fixture.ctx, &o, &fixture.endpoint);
	ASSERT_EQ(fixture.endpoint != NULL);
	atomic_store(&fixture.stop, false);
	fixture.serving = pthread_create(&fixture.thread, NULL, server_thread, &fixture) == 0;
	ASSERT_EQ(fixture.serving);
	ASSERT_EQ(elk_modbus_probe(&o, 1, 2000), ELK_OK);
	/* An unknown unit is an exception reply, which still shows the endpoint alive. */
	ASSERT_EQ(elk_modbus_probe(&o, 9, 2000), ELK_OK);
	fx_stop(&fixture);

	/* A plain endpoint on the port: connecting is not enough. */
	ASSERT_EQ(fx_start(&fixture, XPORT_TCP, false));
	o.link.tcp.port = fixture.port;
	ASSERT_EQ(elk_modbus_probe(&o, 1, 500), ELK_ERR_IO);
	ASSERT_EQ(elk_last_error(NULL)[0] != '\0');
	/* With client certificates required the probe has none and only connects. */
	o.link.tcp.tls.optional_client_certificate = false;
	ASSERT_EQ(elk_modbus_probe(&o, 1, 500), ELK_OK);
}

#else

TEST(ClientTlsNeedsATlsBuild)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*	c = NULL;

	o.link.tcp.tls.enabled = true;
	ASSERT_EQ(elk_client_open(&o, &c) == ELK_ERR_UNSUPPORTED && c == NULL);
	ASSERT_EQ(strstr(elk_last_error(NULL), "without TLS") != NULL);
}

#endif

/* ---- calls that need values only a config can set ---- */

#if WITH_CONFIG

static void
walk_ids(const uint8_t* objects, size_t len, uint8_t* ids, size_t* count)
{
	size_t i = 0;

	*count = 0;
	while (i + 2 <= len && i + 2 + objects[i + 1] <= len)
	{
		ids[(*count)++] = objects[i];
		i += 2u + objects[i + 1];
	}
	ASSERT_EQ(i, len);
}

TEST(ClientConfiguredValuesAndDeviceIdFollowUp)
{
	fx_t			fixture = { 0 };
	char			path[64];
	char			text[2048];
	char			big[3][201];
	FILE*			f;
	u16			port = ts_free_port();
	elk_t*		ctx = NULL;
	elk_options_t	loaded;
	const char*	endpoint = NULL;
	elk_client_t*	c;
	uint8_t			status8 = 0;
	uint8_t			buf[1024];
	uint8_t			ids[16];
	uint8_t			level = 0;
	uint16_t		status, events, messages;
	size_t			n = 0;
	size_t			id_count = 0;

	for (int i = 0; i < 3; i++)
	{
		memset(big[i], 'A' + i, 200);
		big[i][200] = '\0';
	}
	snprintf(text, sizeof(text),
		 "(endpoint \"ep\" (transport tcp) (port %u))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (exception-status 5) (server-id 7) (run-indicator 0) (server-id-additional-data \"AABB\") (com-status 65535) (com-event 128) (com-event 255) (device-id-object 128 \"%s\") (device-id-object 129 \"%s\") (device-id-object 130 \"%s\") (point \"holding-0\" (id (modbus (holding 0))) (static 1)))\n",
		 port, big[0], big[1], big[2]);
	ASSERT_EQ(ts_temp_file(path, sizeof(path), "/tmp/elk-calls-XXXXXX"));
	DEFER(ts_defer_unlink, path);
	f = fopen(path, "w");
	ASSERT_EQ(f != NULL);
	fputs(text, f);
	fclose(f);

	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	fixture.ctx = ctx;
	DEFER(fx_stop, &fixture);
	ASSERT_EQ(ts_endpoint_create_from_config(ctx, &loaded, &endpoint), ELK_OK);
	fixture.endpoint = endpoint;
	atomic_store(&fixture.stop, false);
	fixture.serving = pthread_create(&fixture.thread, NULL, server_thread, &fixture) == 0;
	ASSERT_EQ(fixture.serving);

	{
		elk_client_options_t o = { 0 };

		o.link.tcp.port = port;
		elk_client_open(&o, &c);
	}
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_modbus_read_exception_status(c, 1, &status8) == ELK_OK && status8 == 5);
	ASSERT_EQ(ts_modbus_report_server_id(c, 1, buf, sizeof(buf), &n), ELK_OK);
	ASSERT_EQ(n == 4 && buf[0] == 7 && buf[1] == 0 && buf[2] == 0xAA && buf[3] == 0xBB);
	ASSERT_EQ(ts_modbus_get_comm_event_counter(c, 1, &status, &events) == ELK_OK && status == 0xFFFF);
	ASSERT_EQ(ts_modbus_get_comm_event_log(c, 1, &status, &events, &messages, buf, 64, &n), ELK_OK);
	ASSERT_EQ(status == 0xFFFF && n == 2 && buf[0] == 128 && buf[1] == 255);

	/* 627 bytes of objects over several replies, joined in order. */
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 3, 0, buf, sizeof(buf), &n, &level), ELK_OK);
	walk_ids(buf, n, ids, &id_count);
	ASSERT_EQ(n > 253 && level == 0x83);
	ASSERT_EQ(id_count == 6 && ids[0] == 0 && ids[1] == 1 && ids[2] == 2 && ids[3] == 128 &&
		  ids[4] == 129 && ids[5] == 130);
	/* Starting later starts later. */
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 3, 129, buf, sizeof(buf), &n, NULL), ELK_OK);
	walk_ids(buf, n, ids, &id_count);
	ASSERT_EQ(id_count == 2 && ids[0] == 129 && ids[1] == 130);
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 2, 0, buf, sizeof(buf), &n, NULL), ELK_OK);
	walk_ids(buf, n, ids, &id_count);
	ASSERT_EQ(id_count, 3);
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 4, 130, buf, sizeof(buf), &n, NULL),
		  ELK_OK);
	ASSERT_EQ(n == 202 && buf[0] == 130 && buf[1] == 200);
	/* The buffer is too small for all the replies. */
	ASSERT_EQ(ts_modbus_read_device_identification(c, 1, 3, 0, buf, 300, &n, NULL), ELK_ERR_FRAME);
}

#endif
