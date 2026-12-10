#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include "modbus/ascii.h"
#include "tests/tests_utils/udp_framing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Integration tests for Modbus ASCII over UDP. Each test starts the real binary on
 * a loopback port; server_start() defers its cleanup. The port comes
 * from ts_free_port (a TCP probe; UDP ports are a separate space, so a clash is
 * possible but rare). Readiness comes from the stderr "listening on ASCII-over-UDP" line. */

static ts_server_t g_fx = {
	.pid		= -1,
	.master_fd	= -1,
	.flags		= TS_CAPTURE_STDERR | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
	.label		= "ascii-udp test",
	.ready_needle	= "listening on ASCII-over-UDP"
};

static const u8 READ_HOLDING_0[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

static void
server_start(const char* server_options, const char* devices)
{
	ASSERT_EQ(ts_listener_start(&g_fx, "ascii-udp", "127.0.0.1", AF_INET, "/tmp/elk-ascii-udp-XXXXXX",
				    server_options, devices));
}

static int
client_open(void)
{
	return ts_udp_loopback(g_fx.probe_port, AF_INET, RECV_TIMEOUT_MS);
}

static bool
send_raw(int fd, const char* text)
{
	size_t n = strlen(text);

	return send(fd, text, n, 0) == (ssize_t)n;
}

/* FC08 0x000C counter of `unit`, or 0xFFFF when the query fails. */
static u16
comm_errors(int fd, u8 unit)
{
	u8  diag[] = { FC_DIAGNOSTICS, 0x00, DIAG_SUB_RETURN_BUS_COMM_ERROR_COUNT, 0x00, 0x00 };
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;

	if (!ascii_udp_exchange(fd, unit, diag, sizeof(diag), resp, &len) || len != 5)
		return 0xFFFF;
	return get_be16(resp + 3);
}

SETUP_SUITE()
{
	(void)_ss_arena;
}

TEST(AsciiUdpRoutesByUnit)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(ascii_udp_exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 22);
	ASSERT_EQ(ascii_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 11);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(AsciiUdpAcceptsLowercaseRequestAndRepliesUppercase)
{
	u8  raw[MODBUS_ASCII_MAX_FRAME];
	s32 got;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 43981)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(send_raw(fd, ":010300000001fb\r\n"));
	got = ts_udp_recv(fd, raw, sizeof(raw), RECV_TIMEOUT_MS);
	ASSERT_EQ(got == 15 && memcmp(raw, ":010302ABCD", 11) == 0);
	for (s32 i = 0; i < got; i++)
		ASSERT_EQ(!(raw[i] >= 'a' && raw[i] <= 'f'));
	ASSERT_EQ(raw[got - 2] == '\r' && raw[got - 1] == '\n');
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(AsciiUdpBadLrcIsSilentAndCountsForEveryDevice)
{
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 2)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(send_raw(fd, ":010300000001FA\r\n"));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(comm_errors(fd, 1), 1);
	ASSERT_EQ(comm_errors(fd, 2), 1);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(AsciiUdpMalformedDatagramsAreSilentCountedAndNotResynchronized)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 7)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* Valid frame without CR LF, with only CR, and with trailing bytes. */
	ASSERT_EQ(send_raw(fd, ":010300000001FB"));
	ASSERT_EQ(send_raw(fd, ":010300000001FB\r"));
	ASSERT_EQ(send_raw(fd, ":010300000001FB\r\nX"));
	/* Two complete frames in one datagram, and leading garbage before the colon. */
	ASSERT_EQ(send_raw(fd, ":010300000001FB\r\n:010300000001FB\r\n"));
	ASSERT_EQ(send_raw(fd, "x:010300000001FB\r\n"));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(comm_errors(fd, 1), 5);

	ASSERT_EQ(ascii_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 7);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(AsciiUdpUnknownUnitAndBroadcastAreSilentAndUncounted)
{
	u8  write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x00, 0x2A };
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(ascii_udp_send(fd, 9, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(ascii_udp_send(fd, 0, write_pdu, sizeof(write_pdu)));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(ascii_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 0);
	ASSERT_EQ(comm_errors(fd, 1), 0);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(AsciiUdpRejectsChangeAsciiDelimiter)
{
	u8  req[] = { FC_DIAGNOSTICS, 0x00, 0x03, 0x0A, 0x00 };
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(ascii_udp_exchange(fd, 1, req, sizeof(req), resp, &len));
	ASSERT_EQ(len == 2 && resp[0] == (FC_DIAGNOSTICS | 0x80) && resp[1] == EXC_ILLEGAL_DATA_VALUE);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(AsciiUdpChecksumCorruptFaultDamagesLrcOnly)
{
	u8	  raw[MODBUS_ASCII_MAX_FRAME];
	u8	  decoded[MODBUS_MAX_PDU + 2];
	u8	  addr    = 0;
	const u8* pdu     = NULL;
	u32	  pdu_len = 0;
	s32	  got;
	int	  fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 9)) (fault (kind corrupt) (mode checksum) (percent 100)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(ascii_udp_send(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	got = ts_udp_recv(fd, raw, sizeof(raw), RECV_TIMEOUT_MS);
	ASSERT_EQ(got == 15 && raw[0] == ':' && memcmp(raw + 1, "01030200", 8) == 0);
	ASSERT_EQ(!modbus_ascii_decode(raw, (u32)got, decoded, &addr, &pdu, &pdu_len));
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

