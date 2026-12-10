#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include "modbus/rtu.h"
#include "tests/tests_utils/udp_framing.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

/* Integration tests for RTU-over-UDP (one RTU frame per datagram). Each test starts
 * the real binary on a loopback port; server_start() defers its
 * cleanup. Readiness comes from the stderr "listening on" line. */

static ts_server_t g_fx = {
	.pid		= -1,
	.master_fd	= -1,
	.flags		= TS_CAPTURE_STDERR | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
	.label		= "rtu-udp test",
	.ready_needle	= "RTU-over-UDP listening on"
};

static const u8 READ_HOLDING_0[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
static const u8 WRITE_HOLDING_0[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x04, 0xD2 };
static const u8 DIAG_COMM_ERRORS[] = { FC_DIAGNOSTICS, 0x00, DIAG_SUB_RETURN_BUS_COMM_ERROR_COUNT, 0x00, 0x00 };

static void
server_start(const char* server_options, const char* devices)
{
	ASSERT_EQ(ts_listener_start(&g_fx, "rtu-udp", "127.0.0.1", AF_INET, "/tmp/elk-rtuudp-XXXXXX",
				    server_options, devices));
}

static int
client_open(void)
{
	return ts_udp_loopback(g_fx.probe_port, AF_INET, RECV_TIMEOUT_MS);
}

/* The device's FC08 0x000C bus communication error count. */
static s32
comm_errors(int fd, u8 unit)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;

	if (!rtu_udp_exchange(fd, unit, DIAG_COMM_ERRORS, sizeof(DIAG_COMM_ERRORS), resp, &len) || len != 5)
		return -1;
	return get_be16(resp + 3);
}

SETUP_SUITE()
{
	(void)_ss_arena;
}

TEST(RtuUdpBadCrcAndShortDatagramsAreIgnoredAndBadCrcIsCounted)
{
	u8  frame[MODBUS_RTU_MAX_FRAME];
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0, n;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 7)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(comm_errors(fd, 1), 0);

	n = modbus_rtu_encode(frame, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0));
	frame[n - 1] ^= 0xFF;
	ASSERT_EQ(send(fd, frame, n, 0), (ssize_t)n);
	ASSERT_EQ(udp_silent(fd));

	/* Too short to be a frame: ignored and not counted; empty datagram likewise. */
	ASSERT_EQ(send(fd, frame, 3, 0), 3);
	ASSERT_EQ(send(fd, frame, 0, 0), 0);
	ASSERT_EQ(udp_silent(fd));

	ASSERT_EQ(comm_errors(fd, 1), 1);
	ASSERT_EQ(rtu_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 7);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuUdpIgnoresUnknownUnit)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(rtu_udp_send(fd, 9, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(rtu_udp_exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 22);
	ASSERT_EQ(rtu_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 11);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuUdpBroadcastGetsNoResponseAndIsIgnoredByDefault)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(rtu_udp_send(fd, 0, WRITE_HOLDING_0, sizeof(WRITE_HOLDING_0)));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(rtu_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 0);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuUdpBroadcastExecuteWritesEveryDeviceWithoutResponse)
{
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0;
	int fd;

	server_start("(broadcast-execute on)", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(rtu_udp_send(fd, 0, WRITE_HOLDING_0, sizeof(WRITE_HOLDING_0)));
	ASSERT_EQ(udp_silent(fd));
	ASSERT_EQ(rtu_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 1234);
	ASSERT_EQ(rtu_udp_exchange(fd, 2, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 1234);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuUdpRejectsTwoFramesInOneDatagram)
{
	u8  frame[2 * MODBUS_RTU_MAX_FRAME];
	u8  resp[MODBUS_MAX_PDU];
	u32 len = 0, n;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* Two valid write frames back to back are one invalid datagram: nothing is
	 * executed (the register stays 0) and no reply is sent. */
	n = modbus_rtu_encode(frame, 1, WRITE_HOLDING_0, sizeof(WRITE_HOLDING_0));
	n += modbus_rtu_encode(frame + n, 1, WRITE_HOLDING_0, sizeof(WRITE_HOLDING_0));
	ASSERT_EQ(send(fd, frame, n, 0), (ssize_t)n);
	ASSERT_EQ(udp_silent(fd));

	ASSERT_EQ(rtu_udp_exchange(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), resp, &len));
	ASSERT_EQ(get_be16(resp + 2), 0);
	ASSERT_EQ(comm_errors(fd, 1), 1);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuUdpCorruptChecksumFaultProducesBadCrc)
{
	u8  raw[MODBUS_RTU_MAX_FRAME + 16];
	u8  addr = 0;
	const u8* pdu = NULL;
	u32 pdu_len = 0;
	s32 got;
	int fd;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)) (fault (kind corrupt) (mode checksum) (percent 100)))\n");
	fd = client_open();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(rtu_udp_send(fd, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	got = ts_udp_recv(fd, raw, sizeof(raw), RECV_TIMEOUT_MS);
	ASSERT_EQ(got, 7);	/* addr + 1 fc + 1 byte count + 2 data + CRC */
	ASSERT_EQ(!modbus_rtu_decode(raw, (u32)got, &addr, &pdu, &pdu_len));
	raw[got - 1] ^= 0xFF;	/* undoing the flip restores a valid frame */
	ASSERT_EQ(modbus_rtu_decode(raw, (u32)got, &addr, &pdu, &pdu_len));
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

