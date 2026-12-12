#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/bytes.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "tests/tests_utils/test_support.h"
#include "modbus/ascii.h"
#include "modbus/rtu.h"
#include "tests/tests_utils/udp_framing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Tests that behave the same in udp, rtu-udp and ascii-udp: each runs once per mode
 * (TEST_INPUT_PTR), the input carrying the mode's framing. Mode-specific behavior
 * lives in udp_server.c, rtu_udp_server.c and ascii_udp_server.c. */

typedef struct udp_mode_t udp_mode_t;

/** One UDP mode: how to start it and how to speak its framing. */
struct udp_mode_t
{
	const char* name;
	const char* tmpl;
	const char* ready_needle;
	bool (*send_frame)(int fd, u8 unit, const u8* pdu, u32 pdu_len);
	bool (*exchange)(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len);
	/** Valid frame followed by padding that overflows the server's receive buffer. */
	bool (*send_oversized)(int fd);
};

static const u8 READ_HOLDING_0[]  = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
static const u8 WRITE_HOLDING_0[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x04, 0xD2 };

static bool
mbap_oversized(int fd)
{
	u8 frame[MBAP_MAX_FRAME + 100] = { 0 };

	(void)ts_mbap_encode(frame, 1, 3, READ_HOLDING_0, sizeof(READ_HOLDING_0));
	return send(fd, frame, 300, 0) == 300;
}

static bool
rtu_oversized(int fd)
{
	u8 frame[MODBUS_RTU_MAX_FRAME + 100] = { 0 };

	return modbus_rtu_encode(frame, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0)) > 0 &&
	       send(fd, frame, 300, 0) == 300;
}

static bool
ascii_oversized(int fd)
{
	char big[MODBUS_ASCII_MAX_FRAME + 100];

	memset(big, '0', sizeof(big));
	memcpy(big, ":010300000001FB\r\n", 17);
	return send(fd, big, sizeof(big), 0) == (ssize_t)sizeof(big);
}

static udp_mode_t g_modes[] = {
	{ "udp", "/tmp/elk-udp-XXXXXX", "listening on UDP",
	  mbap_udp_send, mbap_udp_exchange, mbap_oversized },
	{ "rtu-udp", "/tmp/elk-rtuudp-XXXXXX", "RTU-over-UDP listening on",
	  rtu_udp_send, rtu_udp_exchange, rtu_oversized },
	{ "ascii-udp", "/tmp/elk-ascii-udp-XXXXXX", "listening on ASCII-over-UDP",
	  ascii_udp_send, ascii_udp_exchange, ascii_oversized },
};

static ts_server_t g_fx = {
	.pid		= -1,
	.master_fd	= -1,
	.flags		= TS_CAPTURE_STDERR | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
};

static void
server_start(const udp_mode_t* m, const char* devices)
{
	snprintf(g_fx.label, sizeof(g_fx.label), "%s", m->name);
	snprintf(g_fx.ready_needle, sizeof(g_fx.ready_needle), "%s", m->ready_needle);
	ASSERT_EQ(ts_listener_start(&g_fx, m->name, "127.0.0.1", AF_INET, m->tmpl, "", devices));
}

static int
client_open(void)
{
	return ts_udp_loopback(g_fx.probe_port, AF_INET, RECV_TIMEOUT_MS);
}

TEST_WITH_ARG(UdpModesWriteThenRead, _m)
{
	const udp_mode_t* m = _m;
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start(m, TS_HOLDING_DEVICE(1, 0));
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(m->exchange(fd, 1, WRITE_HOLDING_0, sizeof(WRITE_HOLDING_0), resp, &len));
	ASSERT_EQ(len == 5 && resp[0] == FC_WRITE_SINGLE_REGISTER);
	ASSERT_EQ(m->exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 1234);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(UdpModesRouteByUnit, _m)
{
	const udp_mode_t* m = _m;
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start(m, TS_HOLDING_DEVICE(1, 11) TS_HOLDING_DEVICE(2, 22));
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(m->exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 22);
	ASSERT_EQ(m->exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 11);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(UdpModesDropsOversizedDatagram, _m)
{
	const udp_mode_t* m = _m;
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start(m, TS_HOLDING_DEVICE(1, 7));
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* The kernel truncates the datagram on read; it must be dropped, not answered
	 * from the prefix. */
	ASSERT_EQ(m->send_oversized(fd));
	ASSERT_EQ(udp_silent(fd));

	ASSERT_EQ(m->exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 7);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(UdpModesDropFaultStillAppliesWrites, _m)
{
	const udp_mode_t* m = _m;
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	/* Device 1 drops every response; device 2 shares nothing but proves liveness. */
	server_start(m, "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)) (fault (kind drop) (percent 100)))\n" TS_HOLDING_DEVICE(2, 5));
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(m->send_frame(fd, 1, WRITE_HOLDING_0, sizeof(WRITE_HOLDING_0)));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(m->exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 5);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

/* A second server on a port already bound must fail to start (exit 2), not share it. */
TEST_WITH_ARG(UdpModesPortInUseFailsToStart, _m)
{
	const udp_mode_t* m = _m;
	const char* bin    = getenv("ELK_BIN");
	ts_server_t second = { .pid = -1, .master_fd = -1, .label = "udp second",
			       .flags = TS_CAPTURE_STDERR | TS_NULL_STDIN | TS_EXIT_IS_READY };
	char*	    argv[3];
	int	    status = 0;

	server_start(m, TS_HOLDING_DEVICE(1, 1));
	DEFER(ts_defer_server_cleanup, &second);
	argv[0] = (char*)(bin ? bin : "./elk");
	argv[1] = g_fx.config;
	argv[2] = NULL;
	ASSERT_EQ(ts_server_start(&second, argv));
	ASSERT(ts_wait_pid(second.pid, &status, 5000));
	second.pid = -1;
	ASSERT(WIFEXITED(status));
	ASSERT_EQ(WEXITSTATUS(status), 2);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

SETUP_SUITE()
{
	for (size_t i = 0; i < sizeof(g_modes) / sizeof(g_modes[0]); i++)
	{
		TEST_INPUT_PTR(UdpModesWriteThenRead, &g_modes[i]);
		TEST_INPUT_PTR(UdpModesRouteByUnit, &g_modes[i]);
		TEST_INPUT_PTR(UdpModesDropsOversizedDatagram, &g_modes[i]);
		TEST_INPUT_PTR(UdpModesDropFaultStillAppliesWrites, &g_modes[i]);
		TEST_INPUT_PTR(UdpModesPortInUseFailsToStart, &g_modes[i]);
	}
}
