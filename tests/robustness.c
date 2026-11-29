/* Malformed and fragmented frames against real servers, run in-process through the public API:
 * every transport must survive garbage and still answer valid requests afterwards. Garbage is
 * deterministic (fixed-seed LCG), so a failure reproduces. */
#define _GNU_SOURCE
#include "vtest.h"
#include "mogbus.h"
#include "modbus/ascii.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

static u32 g_lcg = 12345;

static u8
next_byte(void)
{
	g_lcg = g_lcg * 1103515245u + 12345u;
	return (u8)(g_lcg >> 16);
}

/* Garbage biased towards bytes that start frames, so it reaches deep parser states. */
static void
fill_garbage(u8* buf, u32 len)
{
	static const u8 interesting[] = { ':', '\r', '\n', 0x00, 0x01, 0x03, 0xFF, 0x2B };

	for (u32 i = 0; i < len; i++)
	{
		u8 b = next_byte();

		buf[i] = (b & 3) == 0 ? interesting[b % sizeof(interesting)] : next_byte();
	}
}

typedef struct fixture_t fixture_t;
struct fixture_t
{
	mogbus_t*		ctx;
	mogbus_server_t*	server;
	mogbus_mode_t		mode;
	u16			port;
};

/* Asserts on every step; the caller DEFERs fixture_stop on `f` (zeroed) before calling it. */
static void
fixture_start(fixture_t* f, mogbus_mode_t mode)
{
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16,
				      .kind = MOGBUS_POINT_STATIC, .value = 0x1234 };
	mogbus_server_options_t	o = mogbus_server_options_defaults();
	mogbus_device_t*	dev = NULL;

	mogbus_create(&f->ctx);
	f->mode = mode;
	f->port = ts_free_port();
	ASSERT_MSG(f->ctx, "mode %d: no context", (int)mode);
	mogbus_add_device(f->ctx, 1, "robust", &dev);
	ASSERT_MSG(dev, "mode %d: no device", (int)mode);
	ASSERT_MSG(mogbus_device_add_point(dev, &p) == MOGBUS_OK, "mode %d: add point", (int)mode);
	o.mode = mode;
	o.port = f->port;
	mogbus_server_create(f->ctx, &o, &f->server);
	ASSERT_MSG(f->server, "mode %d: no server", (int)mode);
}

static void
fixture_stop(void* fixture)
{
	fixture_t* f = fixture;

	ts_defer_server_close(&f->server);
	ts_defer_destroy(&f->ctx);
}

static bool
is_datagram(mogbus_mode_t mode)
{
	return mode == MOGBUS_MODE_UDP || mode == MOGBUS_MODE_RTU_UDP || mode == MOGBUS_MODE_ASCII_UDP;
}

static int
client_open(const fixture_t* f)
{
	return is_datagram(f->mode) ? ts_udp_loopback(f->port, AF_INET, 1000)
				    : ts_connect_loopback(f->port, AF_INET, 1000);
}

/* Steps the server for `ms` milliseconds. */
static void
step_for(fixture_t* f, u32 ms)
{
	u64 until = os_now_ms() + ms;

	while (os_now_ms() < until)
		(void)mogbus_server_step(f->server, 1);
}

/* The read-holding request in the mode's framing. */
static u32
encode_request(mogbus_mode_t mode, u8* out)
{
	switch (mode)
	{
		case MOGBUS_MODE_RTU_TCP:
		case MOGBUS_MODE_RTU_UDP:	return modbus_rtu_encode(out, 1, READ_HOLDING, sizeof(READ_HOLDING));
		case MOGBUS_MODE_ASCII_TCP:
		case MOGBUS_MODE_ASCII_UDP:	return modbus_ascii_encode(out, 1, READ_HOLDING, sizeof(READ_HOLDING));
		default:			return ts_mbap_encode(out, 1, 0x4242, READ_HOLDING, sizeof(READ_HOLDING));
	}
}

/* Reads one reply while stepping the server and checks it carries register value 0x1234. */
static bool
expect_reply(fixture_t* f, int fd)
{
	u8	buf[MODBUS_ASCII_MAX_FRAME];
	u32	len = 0;
	u64	deadline = os_now_ms() + 2000;

	while (os_now_ms() < deadline && len < sizeof(buf))
	{
		struct pollfd	pfd = { .fd = fd, .events = POLLIN };
		ssize_t		got;
		u8		decoded[MODBUS_MAX_PDU + 2];
		u8		addr = 0;
		const u8*	pdu = NULL;
		u32		pdu_len = 0;
		u32		frame_len = 0;

		(void)mogbus_server_step(f->server, 1);
		if (poll(&pfd, 1, 0) <= 0)
			continue;
		got = recv(fd, buf + len, sizeof(buf) - len, 0);
		if (got <= 0)
			return false;
		len += (u32)got;
		switch (f->mode)
		{
			case MOGBUS_MODE_RTU_TCP:
			case MOGBUS_MODE_RTU_UDP:
				if (!modbus_rtu_decode(buf, len, &addr, &pdu, &pdu_len))
					continue;
				break;
			case MOGBUS_MODE_ASCII_TCP:
			case MOGBUS_MODE_ASCII_UDP:
				if (modbus_ascii_scan(buf, len, &frame_len) != MODBUS_ASCII_SCAN_FRAME ||
				    !modbus_ascii_decode(buf, frame_len, decoded, &addr, &pdu, &pdu_len))
					continue;
				break;
			default:
				if (len < MBAP_HEADER_SIZE + 4)
					continue;
				addr    = buf[6];
				pdu     = buf + MBAP_HEADER_SIZE;
				pdu_len = len - MBAP_HEADER_SIZE;
				break;
		}
		return addr == 1 && pdu_len == 4 && pdu[0] == FC_READ_HOLDING_REGISTERS &&
		       pdu[2] == 0x12 && pdu[3] == 0x34;
	}
	return false;
}

/* A valid request on a fresh client gets the right answer. */
static void
still_answers(fixture_t* f)
{
	u8	req[MODBUS_ASCII_MAX_FRAME];
	u32	len = encode_request(f->mode, req);
	int	fd = client_open(f);

	DEFER(ts_defer_close_fd, &fd);
	ASSERT_MSG(fd >= 0, "mode %d: connect", (int)f->mode);
	step_for(f, 30);	/* let RTU see a frame gap and the server accept */
	ASSERT_MSG(send(fd, req, len, MSG_NOSIGNAL) == (ssize_t)len, "mode %d: send", (int)f->mode);
	ASSERT_MSG(expect_reply(f, fd), "mode %d: no valid reply", (int)f->mode);
}

static void
fragmented_request_is_answered(mogbus_mode_t mode)
{
	fixture_t	f = { 0 };
	u8		req[MODBUS_ASCII_MAX_FRAME];
	u32		len;
	int		fd = -1;

	DEFER(fixture_stop, &f);
	DEFER(ts_defer_close_fd, &fd);
	fixture_start(&f, mode);
	len = encode_request(mode, req);
	fd  = client_open(&f);
	ASSERT_MSG(fd >= 0, "mode %d: connect", (int)mode);
	step_for(&f, 10);
	/* One byte per send, the server stepping in between (well under the RTU frame gap). */
	for (u32 i = 0; i < len; i++)
	{
		ASSERT_MSG(send(fd, req + i, 1, MSG_NOSIGNAL) == 1, "mode %d: byte %u", (int)mode, i);
		(void)mogbus_server_step(f.server, 0);
	}
	ASSERT_MSG(expect_reply(&f, fd), "mode %d: no reply", (int)mode);
}

static void
survives_stream_garbage(mogbus_mode_t mode)
{
	fixture_t	f = { 0 };

	DEFER(fixture_stop, &f);
	fixture_start(&f, mode);
	for (u32 round = 0; round < 20; round++)
	{
		u8	garbage[700];
		u32	len = 1 + next_byte() % sizeof(garbage);
		int	fd = client_open(&f);

		DEFER(ts_defer_close_fd, &fd);
		ASSERT_MSG(fd >= 0, "mode %d round %u: connect", (int)mode, round);
		fill_garbage(garbage, len);
		/* Random chunks; a send may fail once MBAP has closed the connection, which is fine. */
		for (u32 sent = 0; sent < len;)
		{
			u32 chunk = 1 + next_byte() % 64;

			if (chunk > len - sent)
				chunk = len - sent;
			if (send(fd, garbage + sent, chunk, MSG_NOSIGNAL) != (ssize_t)chunk)
				break;
			sent += chunk;
			(void)mogbus_server_step(f.server, 0);
		}
		close(fd);
		fd = -1;
		step_for(&f, 5);
		still_answers(&f);
	}
}

static void
survives_datagram_garbage(mogbus_mode_t mode)
{
	fixture_t	f = { 0 };
	u8		req[MODBUS_ASCII_MAX_FRAME];
	u32		len;
	int		fd = -1;

	DEFER(fixture_stop, &f);
	DEFER(ts_defer_close_fd, &fd);
	fixture_start(&f, mode);
	fd = client_open(&f);
	ASSERT_MSG(fd >= 0, "mode %d: connect", (int)mode);
	for (u32 i = 0; i < 200; i++)
	{
		u8	garbage[600];
		u32	glen = 1 + next_byte() % sizeof(garbage);

		fill_garbage(garbage, glen);
		ASSERT_MSG(send(fd, garbage, glen, MSG_NOSIGNAL) == (ssize_t)glen,
			   "mode %d: garbage datagram %u", (int)mode, i);
		(void)mogbus_server_step(f.server, 0);
	}
	/* A valid frame split over two datagrams is two malformed datagrams: no reply at all. */
	len = encode_request(mode, req);
	ASSERT_MSG(send(fd, req, len / 2, MSG_NOSIGNAL) == (ssize_t)(len / 2), "mode %d: first half", (int)mode);
	ASSERT_MSG(send(fd, req + len / 2, len - len / 2, MSG_NOSIGNAL) == (ssize_t)(len - len / 2),
		   "mode %d: second half", (int)mode);
	step_for(&f, 50);
	ASSERT_MSG(ts_no_data(fd, 1), "mode %d: reply to split datagrams", (int)mode);
	close(fd);
	fd = -1;
	still_answers(&f);
}

static const mogbus_mode_t STREAM_MODES[] = { MOGBUS_MODE_TCP, MOGBUS_MODE_RTU_TCP, MOGBUS_MODE_ASCII_TCP };
static const mogbus_mode_t DATAGRAM_MODES[] = { MOGBUS_MODE_UDP, MOGBUS_MODE_RTU_UDP, MOGBUS_MODE_ASCII_UDP };

TEST(RobustStreamTransportsAnswerAByteAtATimeRequest)
{
	for (u32 i = 0; i < sizeof(STREAM_MODES) / sizeof(STREAM_MODES[0]); i++)
		fragmented_request_is_answered(STREAM_MODES[i]);
}

TEST(RobustEveryTransportSurvivesGarbage)
{
	for (u32 i = 0; i < 6; i++)
	{
		if (i < 3)
			survives_stream_garbage(STREAM_MODES[i]);
		else
			survives_datagram_garbage(DATAGRAM_MODES[i - 3]);
	}
}
