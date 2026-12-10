#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/bytes.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/udp_framing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Integration tests for Modbus UDP. Each test starts the real binary on a loopback
 * port; server_start() defers its cleanup. The port comes from
 * ts_free_port (a TCP probe; UDP ports are a separate space, so a clash is possible
 * but rare). Readiness comes from the stderr "listening on UDP" line. */

static ts_server_t g_fx = {
	.pid		= -1,
	.master_fd	= -1,
	.flags		= TS_CAPTURE_STDERR | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
	.label		= "udp test",
	.ready_needle	= "listening on UDP"
};

static const u8 READ_HOLDING_0[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

static void
server_start(const char* server_options, const char* devices)
{
	ASSERT_EQ(ts_listener_start(&g_fx, "udp", "127.0.0.1", AF_INET, "/tmp/elk-udp-XXXXXX",
				    server_options, devices));
}

static int
client_open(void)
{
	return ts_udp_loopback(g_fx.probe_port, AF_INET, RECV_TIMEOUT_MS);
}

SETUP_SUITE()
{
	(void)_ss_arena;
}

TEST(UdpRoutesByUnitAndUnknownUnitGetsGatewayException)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(mbap_udp_exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 22);
	ASSERT_EQ(mbap_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 11);
	ASSERT_EQ(mbap_udp_exchange(fd, 9, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(len == 2 && resp[0] == (FC_READ_HOLDING_REGISTERS | 0x80) &&
		  resp[1] == EXC_GATEWAY_TARGET_FAILED);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(UdpAnyUnitDeviceAnswersUnknownUnits)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)))\n(device \"dev-2\" (id (modbus 2)) (any-unit on) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(mbap_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 11);
	ASSERT_EQ(mbap_udp_exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 22);
	ASSERT_EQ(mbap_udp_exchange(fd, 9, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(resp[0] == FC_READ_HOLDING_REGISTERS && len == 4 && get_be16(resp + 2) == 22);
	ASSERT_EQ(mbap_udp_exchange(fd, 255, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(resp[0] == FC_READ_HOLDING_REGISTERS && get_be16(resp + 2) == 22);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(UdpIgnoresMalformedDatagramsAndKeepsServing)
{
	u8  frame[MBAP_MAX_FRAME + 40];
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0, n;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 7)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* Bad protocol id. */
	n = ts_mbap_encode(frame, 1, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0));
	frame[3] = 1;
	ASSERT_EQ(send(fd, frame, n, 0), (ssize_t)n);
	ASSERT_EQ(udp_silent(fd));

	/* Length field larger than the datagram, and smaller than it. */
	n = ts_mbap_encode(frame, 1, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0));
	ASSERT_EQ(send(fd, frame, n - 1, 0), (ssize_t)(n - 1));
	ASSERT_EQ(udp_silent(fd));
	frame[n] = 0;
	ASSERT_EQ(send(fd, frame, n + 1, 0), (ssize_t)(n + 1));
	ASSERT_EQ(udp_silent(fd));

	/* Shorter than a header, header only, and an empty datagram. */
	ASSERT_EQ(send(fd, frame, 3, 0), 3);
	ASSERT_EQ(send(fd, frame, MBAP_HEADER_SIZE, 0), MBAP_HEADER_SIZE);
	ASSERT_EQ(send(fd, frame, 0, 0), 0);
	ASSERT_EQ(udp_silent(fd));

	ASSERT_EQ(mbap_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 7);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(UdpDelayFaultDoesNotBlockOtherPeers)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	u64 start, fast_ms, delayed_ms;
	u16 tid_slow = ts_next_tid();
	int slow, fast;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)) (fault (kind delay) (delay-ms 500) (percent 100)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n");
	slow = client_open();
	DEFER(ts_defer_close_fd, &slow);
	fast = client_open();
	DEFER(ts_defer_close_fd, &fast);
	ASSERT(slow >= 0 && fast >= 0);

	start = os_now_ms();
	ASSERT_EQ(ts_mbap_send(slow, 1, tid_slow, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(mbap_udp_exchange(fast, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	fast_ms = os_now_ms() - start;
	ASSERT_EQ(get_be16(resp + 2), 22);

	ASSERT_EQ(ts_udp_mbap_recv(slow, 1, tid_slow, resp, &len, 2000));
	delayed_ms = os_now_ms() - start;
	ASSERT_EQ(get_be16(resp + 2), 11);
	ASSERT_EQ(fast_ms < 300);
	ASSERT_EQ(delayed_ms >= 400);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(UdpRepliesToEachPeerSeparately)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	u16 tid_a = ts_next_tid();
	u16 tid_b = ts_next_tid();
	int a, b;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 33)))\n");
	a = client_open();
	DEFER(ts_defer_close_fd, &a);
	b = client_open();
	DEFER(ts_defer_close_fd, &b);
	ASSERT(a >= 0 && b >= 0);

	/* Interleaved requests from two source ports each get their own reply. */
	ASSERT_EQ(ts_mbap_send(a, 1, tid_a, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(ts_mbap_send(b, 1, tid_b, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(ts_udp_mbap_recv(b, 1, tid_b, resp, &len, RECV_TIMEOUT_MS));
	ASSERT_EQ(get_be16(resp + 2), 33);
	ASSERT_EQ(ts_udp_mbap_recv(a, 1, tid_a, resp, &len, RECV_TIMEOUT_MS));
	ASSERT_EQ(get_be16(resp + 2), 33);
	ASSERT_EQ(udp_silent(a) && udp_silent(b));
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(UdpExceptionFaultReplacesResponse)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)) (fault (kind error) (code 6) (percent 100)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(mbap_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(len == 2 && resp[0] == (FC_READ_HOLDING_REGISTERS | 0x80) && resp[1] == 6);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

