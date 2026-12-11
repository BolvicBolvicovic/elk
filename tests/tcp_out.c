/* The outbound stream medium (net_tcp_out) against a listener the test owns, with a line-echo
 * test adapter: connect and exchange, reconnect with backoff, the send queue and the link faults. */
#define _GNU_SOURCE
#include "vtest.h"
#include "net/net_bind.h"
#include "net/net_link.h"
#include "net/net_obs.h"
#include "net/net_tcp_out.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <string.h>

enum
{
	WAIT_MS = 10000,	/* generous: nothing here depends on beating it */
	HELLO_LEN = 6,
};

static const u8 HELLO[HELLO_LEN] = { 'h', 'e', 'l', 'l', 'o', '\n' };

/* The test adapter: sends "hello\n" when connected and keeps what the server writes back. */
typedef struct
{
	u32		connects;
	u32		disconnects;
	net_close_reason_t last_reason;
	u8		rx[256];
	u32		rx_len;
	bool		close_ask;
	net_tcp_out_t*	out;
} echo_t;

typedef struct
{
	net_obs_t	obs;
	echo_t		echo;
	net_tcp_out_t	out;
	os_socket_t	listener;
	os_socket_t	conn;
	u16		port;
	bool		inited;
} fix_t;

static fix_t fix;	/* net_obs_t is large: one per process, set up again by every test */

static void
echo_connected(void* actx, u64 now_ms)
{
	echo_t* e = actx;

	(void)now_ms;
	e->connects++;
	e->rx_len = 0;
	(void)net_tcp_out_send(e->out, HELLO, HELLO_LEN);
}

static void
echo_feed(void* actx, const u8* data, u32 n, u64 now_ms)
{
	echo_t* e = actx;

	(void)now_ms;
	if (e->rx_len + n <= sizeof(e->rx))
	{
		memcpy(e->rx + e->rx_len, data, n);
		e->rx_len += n;
	}
}

static void
echo_disconnected(void* actx, net_close_reason_t reason, u64 now_ms)
{
	echo_t* e = actx;

	(void)now_ms;
	e->disconnects++;
	e->last_reason = reason;
}

static u64
echo_deadline(void* actx, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
	return 0;
}

static void
echo_tick(void* actx, u64 now_ms)
{
	(void)actx;
	(void)now_ms;
}

static bool
echo_close_requested(void* actx)
{
	echo_t* e = actx;
	bool	ask = e->close_ask;

	e->close_ask = false;
	return ask;
}

static const net_out_proto_t ECHO_PROTO = {
	.name            = "echo",
	.connected       = echo_connected,
	.feed            = echo_feed,
	.disconnected    = echo_disconnected,
	.deadline        = echo_deadline,
	.tick            = echo_tick,
	.close_requested = echo_close_requested,
};

static void
fix_cleanup(void* arg)
{
	fix_t* f = arg;

	if (f->inited)
		net_tcp_out_close(&f->out);
	if (os_socket_valid(f->conn))
		os_socket_close(f->conn);
	if (os_socket_valid(f->listener))
		os_socket_close(f->listener);
	f->conn     = OS_SOCKET_INVALID;
	f->listener = OS_SOCKET_INVALID;
	f->inited   = false;
}

static const net_tcp_out_options_t FAST = {
	.backoff_min_ms     = 20,
	.backoff_max_ms     = 100,
	.connect_timeout_ms = 500,
};

/* Starts the medium towards a fresh port; the listener is opened by the test (or not). */
static void
fix_start(fix_t* f, bool listen)
{
	memset(f, 0, sizeof(*f));
	f->listener = OS_SOCKET_INVALID;
	f->conn     = OS_SOCKET_INVALID;
	f->port     = ts_free_port();
	ASSERT(f->port != 0);
	ASSERT_EQ(net_obs_init(&f->obs, "test", NULL, 0), 0);
	f->echo.out = &f->out;
	ASSERT(net_tcp_out_init(&f->out, &ECHO_PROTO, &f->echo, "127.0.0.1", f->port, &FAST, &f->obs));
	f->inited = true;
	if (listen)
	{
		f->listener = net_tcp_listen("127.0.0.1", f->port, 4);
		ASSERT(os_socket_valid(f->listener));
	}
}

typedef bool (*cond_fn)(fix_t* f);

/* Steps the medium until cond holds or the time is up; always at least one step. */
static bool
pump(fix_t* f, cond_fn cond, u32 timeout_ms)
{
	u64 deadline = os_now_ms() + timeout_ms;

	do
	{
		(void)net_tcp_out_step(&f->out, 5);
		if (cond && cond(f))
			return true;
	} while (os_now_ms() < deadline);
	return cond ? cond(f) : false;
}

static bool
cond_up(fix_t* f)
{
	return f->out.state == NET_OUT_UP;
}

static bool
cond_accepted(fix_t* f)
{
	os_addr_t	peer;
	os_socket_t	fd;

	if (os_socket_valid(f->conn))
		return true;
	fd = os_tcp_accept(f->listener, &peer);
	if (!os_socket_valid(fd))
		return false;
	f->conn = fd;
	return true;
}

static bool
cond_down(fix_t* f)
{
	return f->out.state != NET_OUT_UP;
}

static bool
cond_disconnected_once(fix_t* f)
{
	return f->echo.disconnects >= 1;
}

static bool
cond_connected_twice(fix_t* f)
{
	return f->echo.connects >= 2 &&
	       f->out.state == NET_OUT_UP;
}

static bool
cond_rx_echo(fix_t* f)
{
	return f->echo.rx_len >= 5;
}

/* Reads from the accepted connection while stepping the medium: bytes read, 0 when nothing
 * came by the deadline or -1 at end of stream. Stops once @p want bytes are in. */
static s32
srv_read(fix_t* f, u8* buf, u32 want, u32 timeout_ms)
{
	u64 deadline = os_now_ms() + timeout_ms;
	u32 got      = 0;

	do
	{
		s64 n;

		(void)net_tcp_out_step(&f->out, 5);
		n = os_socket_recv(f->conn, buf + got, want - got);
		if (n == 0)
			return got ? (s32)got : -1;
		if (n > 0)
			got += (u32)n;
		else if (!os_retry())
			return -1;
		if (got >= want)
			return (s32)got;
	} while (os_now_ms() < deadline);
	return (s32)got;
}

/* Brings the medium up against the listener and consumes the handshake the adapter sends. */
static void
fix_connected(fix_t* f)
{
	u8 buf[HELLO_LEN];

	ASSERT(pump(f, cond_up, WAIT_MS));
	ASSERT(pump(f, cond_accepted, WAIT_MS));
	ASSERT_EQ(srv_read(f, buf, HELLO_LEN, WAIT_MS), (s32)HELLO_LEN);
	ASSERT_EQ(buf, HELLO, HELLO_LEN);
}

static void
set_link(fix_t* f, net_link_kind_t kind, u32 delay_ms)
{
	net_link_fault_t fault = { .percent = 100, .delay_ms = delay_ms };

	net_link_set(&f->obs.link, kind, &fault, os_now_ms());
}

TEST(OutConnectsAndExchanges)
{
	fix_t*	f = &fix;
	u8	buf[16];

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	ASSERT(f->out.state != NET_OUT_UP);
	ASSERT(!net_tcp_out_send(&f->out, HELLO, HELLO_LEN));	/* not up: refused */
	fix_connected(f);
	ASSERT_EQ(f->echo.connects, 1u);
	ASSERT_EQ(f->obs.metrics.frames[NET_FRAME_SENT], (u64)1);
	ASSERT_EQ(f->obs.metrics.bytes[NET_FRAME_SENT], (u64)HELLO_LEN);

	ASSERT_EQ(os_socket_send(f->conn, "echo\n", 5), (s64)5);
	ASSERT(pump(f, cond_rx_echo, WAIT_MS));
	ASSERT_EQ(f->echo.rx, "echo\n", 5);
	ASSERT_EQ(f->obs.metrics.bytes[NET_FRAME_RECEIVED], (u64)5);

	ASSERT(net_tcp_out_send(&f->out, (const u8*)"abc\n", 4));
	ASSERT_EQ(srv_read(f, buf, 4, WAIT_MS), 4);
	ASSERT_EQ(buf, "abc\n", 4);
	ASSERT_EQ(net_tcp_out_pending(&f->out), 0u);
	ASSERT_EQ(f->obs.metrics.frames[NET_FRAME_SENT], (u64)2);
}

TEST(OutInitFailsWhenTheHostDoesNotResolve)
{
	fix_t*	f = &fix;

	memset(f, 0, sizeof(*f));
	ASSERT_EQ(net_obs_init(&f->obs, "test", NULL, 0), 0);
	ASSERT(!net_tcp_out_init(&f->out, &ECHO_PROTO, &f->echo, "no host.invalid", 1883, &FAST, &f->obs));
}

TEST(OutConnectsOnceTheServerAppears)
{
	fix_t* f = &fix;

	DEFER(fix_cleanup, f);
	fix_start(f, false);
	/* Nothing listens: attempts are refused (or time out) and retried. */
	ASSERT(!pump(f, cond_up, 300));
	ASSERT_EQ(f->echo.connects, 0u);
	f->listener = net_tcp_listen("127.0.0.1", f->port, 4);
	ASSERT(os_socket_valid(f->listener));
	fix_connected(f);
	ASSERT_EQ(f->echo.connects, 1u);
}

/* A connect that never completes (the listener's backlog is full, the SYN is dropped) is not a
 * connection when the connect timeout passes. */
TEST(OutConnectTimeoutIsNotAConnection)
{
	fix_t*		f = &fix;
	os_socket_t	fill[8];
	os_addr_t	addr;

	DEFER(fix_cleanup, f);
	fix_start(f, false);
	/* Not 0: macOS reads that as the system maximum, and the connect would complete. */
	f->listener = net_tcp_listen("127.0.0.1", f->port, 1);
	ASSERT(os_socket_valid(f->listener));
	ASSERT(os_addr_parse(&addr, "127.0.0.1", f->port));
	for (u32 i = 0; i < 8u; i++)
	{
		fill[i] = os_socket_open(&addr, false);
		ASSERT(os_socket_valid(fill[i]));
		(void)os_connect(fill[i], &addr);
	}
	/* The first attempts may complete from the queue; only a connection the listener never accepted
	 * and that the medium reports must be a real one. */
	(void)pump(f, NULL, 1200);
	for (u32 i = 0; i < 8u; i++)
		os_socket_close(fill[i]);
	ASSERT_EQ(f->echo.connects, 0u);
}

TEST(OutReconnectsWhenTheServerCloses)
{
	fix_t* f = &fix;

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	os_socket_close(f->conn);
	f->conn = OS_SOCKET_INVALID;
	ASSERT(pump(f, cond_disconnected_once, WAIT_MS));
	ASSERT_EQ(f->echo.last_reason, NET_CLOSE_PEER);
	ASSERT(pump(f, cond_connected_twice, WAIT_MS));
	ASSERT(pump(f, cond_accepted, WAIT_MS));
	{
		u8 buf[HELLO_LEN];

		ASSERT_EQ(srv_read(f, buf, HELLO_LEN, WAIT_MS), (s32)HELLO_LEN);
		ASSERT_EQ(buf, HELLO, HELLO_LEN);
	}
}

TEST(OutAdapterCloseRequestReconnects)
{
	fix_t* f = &fix;

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	f->echo.close_ask = true;
	ASSERT(pump(f, cond_disconnected_once, WAIT_MS));
	ASSERT_EQ(f->echo.last_reason, NET_CLOSE_ERROR);
	ASSERT(pump(f, cond_connected_twice, WAIT_MS));
}

TEST(OutSendQueueRefusesAFrameThatDoesNotFit)
{
	fix_t*	f = &fix;
	u8	big[3000];
	u8	buf[3200];

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	memset(big, 'x', sizeof(big));
	/* Two frames in one go: the second does not fit the 4096 byte queue until the first is written. */
	ASSERT(net_tcp_out_send(&f->out, big, sizeof(big)));
	ASSERT(!net_tcp_out_send(&f->out, big, sizeof(big)));
	ASSERT_EQ(net_tcp_out_pending(&f->out), (u32)sizeof(big));
	ASSERT_EQ(srv_read(f, buf, sizeof(big), WAIT_MS), (s32)sizeof(big));
	ASSERT_EQ(net_tcp_out_pending(&f->out), 0u);
	ASSERT(net_tcp_out_send(&f->out, big, 100));	/* room again */

	/* The frame count limits it too. */
	for (u32 i = 0; i < NET_OUT_FRAMES_MAX - 1; i++)
		ASSERT(net_tcp_out_send(&f->out, big, 10));
	ASSERT(!net_tcp_out_send(&f->out, big, 10));
	ASSERT(!net_tcp_out_send(&f->out, big, 0));	/* an empty frame is no frame */
}

TEST(OutQueuedFramesArriveInOrder)
{
	fix_t*	f = &fix;
	u8	buf[64];
	char	expect[64] = "";

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	for (u32 i = 0; i < 5; i++)
	{
		char line[8];

		ASSERT_EQ(snprintf(line, sizeof(line), "m%u\n", i), 3);
		ASSERT(net_tcp_out_send(&f->out, (const u8*)line, 3));
		strcat(expect, line);
	}
	ASSERT_EQ(srv_read(f, buf, 15, WAIT_MS), 15);
	ASSERT_EQ(buf, expect, 15);
}

TEST(OutLinkDropDiscardsTheFrame)
{
	fix_t*	f = &fix;
	u8	buf[8];

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	set_link(f, NET_LINK_DROP, 0);
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"lost\n", 5));
	ASSERT_EQ(srv_read(f, buf, 5, 300), 0);
	ASSERT_EQ(net_tcp_out_pending(&f->out), 0u);
	ASSERT(f->out.state == NET_OUT_UP);
	ASSERT_EQ(f->obs.link.fired[NET_LINK_DROP], (u64)1);
	ASSERT(net_link_clear(&f->obs.link, NET_LINK_DROP));
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"kept\n", 5));
	ASSERT_EQ(srv_read(f, buf, 5, WAIT_MS), 5);
	ASSERT_EQ(buf, "kept\n", 5);
}

TEST(OutLinkDelayHoldsTheFrame)
{
	fix_t*	f = &fix;
	u8	buf[8];
	u64	sent_at;

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	set_link(f, NET_LINK_DELAY, 300);
	sent_at = os_now_ms();
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"late\n", 5));
	ASSERT_EQ(srv_read(f, buf, 5, 100), 0);
	ASSERT_EQ(srv_read(f, buf, 5, WAIT_MS), 5);
	ASSERT(os_now_ms() >= sent_at + 300);
	ASSERT_EQ(buf, "late\n", 5);
}

TEST(OutLinkCorruptFlipsOneByte)
{
	fix_t*	f = &fix;
	u8	buf[8];
	u32	diff = 0;

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	set_link(f, NET_LINK_CORRUPT, 0);
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"abcde", 5));
	ASSERT_EQ(srv_read(f, buf, 5, WAIT_MS), 5);
	for (u32 i = 0; i < 5; i++)
		diff += buf[i] != "abcde"[i];
	ASSERT_EQ(diff, 1u);
	ASSERT_EQ(f->obs.link.fired[NET_LINK_CORRUPT], (u64)1);
}

TEST(OutLinkDisconnectClosesAndReconnects)
{
	fix_t*	f = &fix;
	u8	buf[8];

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	set_link(f, NET_LINK_DISCONNECT, 0);
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"gone\n", 5));
	ASSERT_EQ(srv_read(f, buf, 5, WAIT_MS), -1);	/* end of stream, the frame never arrived */
	ASSERT(pump(f, cond_disconnected_once, WAIT_MS));
	ASSERT_EQ(f->echo.last_reason, NET_CLOSE_DISCONNECT_FAULT);
	ASSERT(net_link_clear(&f->obs.link, NET_LINK_DISCONNECT));
	os_socket_close(f->conn);
	f->conn = OS_SOCKET_INVALID;
	ASSERT(pump(f, cond_connected_twice, WAIT_MS));
	ASSERT(pump(f, cond_accepted, WAIT_MS));
	ASSERT_EQ(srv_read(f, buf, HELLO_LEN, WAIT_MS), (s32)HELLO_LEN);
}

TEST(OutLinkRestartStaysDownThenReconnects)
{
	fix_t*	f = &fix;
	u8	buf[8];
	u64	fired_at;

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	fix_connected(f);
	set_link(f, NET_LINK_RESTART, 1500);
	fired_at = os_now_ms();
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"boom\n", 5));
	ASSERT_EQ(srv_read(f, buf, 5, WAIT_MS), -1);
	ASSERT(pump(f, cond_disconnected_once, WAIT_MS));
	ASSERT_EQ(f->echo.last_reason, NET_CLOSE_RESTART_FAULT);
	ASSERT(f->obs.link.restart.down);
	ASSERT(net_link_clear(&f->obs.link, NET_LINK_RESTART));
	os_socket_close(f->conn);
	f->conn = OS_SOCKET_INVALID;
	ASSERT(!pump(f, cond_up, 100));	/* still down, whatever the backoff would say */
	ASSERT(pump(f, cond_connected_twice, WAIT_MS));
	ASSERT(os_now_ms() >= fired_at + 1500);
	ASSERT(!f->obs.link.restart.down);
	ASSERT(pump(f, cond_accepted, WAIT_MS));
	ASSERT_EQ(srv_read(f, buf, HELLO_LEN, WAIT_MS), (s32)HELLO_LEN);
}

static u32
hook_drop_x(void* user, net_frame_dir_t dir, const char* peer, u8* data, u32 len, u32 capacity)
{
	(void)user;
	(void)dir;
	(void)peer;
	(void)capacity;
	return data[0] == 'x' ? 0 : len;
}

TEST(OutFrameHookCanDropAFrame)
{
	fix_t*	f = &fix;
	u8	buf[8];

	DEFER(fix_cleanup, f);
	fix_start(f, true);
	f->obs.frame_fn = hook_drop_x;
	fix_connected(f);
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"xdrop\n", 6));	/* accepted, then dropped by the hook */
	ASSERT(net_tcp_out_send(&f->out, (const u8*)"keep\n", 5));
	ASSERT_EQ(srv_read(f, buf, 5, WAIT_MS), 5);
	ASSERT_EQ(buf, "keep\n", 5);
	ASSERT_EQ(f->obs.metrics.frames[NET_FRAME_SENT], (u64)2);	/* hello and keep */
}
