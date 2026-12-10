#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Integration tests for RTU-over-TCP. Each test starts a real server on a dynamic
 * loopback port; server_start() defers its cleanup, so a failing ASSERT cannot leave
 * an orphan server or temp config behind.
 * Readiness comes from stderr log polling: no probe client consumes a slot. */

static ts_server_t g_fx = {
	.pid		= -1,
	.master_fd	= -1,
	.probe_family	= AF_INET,
	.flags		= TS_CAPTURE_STDERR | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
	.label		= "rtu-tcp test",
	.ready_needle	= "listening on"
};

static bool
recv_rtu_resp(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	return ts_rtu_recv(fd, addr, pdu, pdu_len, timeout_ms, true);
}

static void
server_start(const char* server_options, const char* devices)
{
	ASSERT_EQ(ts_listener_start(&g_fx, "rtu-tcp", "127.0.0.1", AF_INET, "/tmp/elk-rtutcp-XXXXXX",
				  server_options, devices));
}

static int
connect_port(u32 tries, u32 timeout_ms)
{
	(void)tries;	/* readiness is established by stderr polling at startup */
	return ts_connect_loopback(g_fx.probe_port, AF_INET, timeout_ms);
}

SETUP_SUITE()
{
	(void)_ss_arena;
}

TEST(RtuOverTcpBadCrcGetsNoResponse)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	frame[flen - 1] ^= 0xFF;
	ASSERT_EQ(ts_send_socket(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 250), false);

	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuOverTcpBroadcastExecuteWritesAllDevicesWithoutResponse)
{
	int fd;
	u8 write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x00, 0x2A };
	u8 read_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("(broadcast-execute on)",
		     "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 0, write_pdu, sizeof(write_pdu));
	ASSERT_EQ(ts_send_socket(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 250), false);

	for (u8 unit = 1; unit <= 2; unit++)
	{
		flen = modbus_rtu_encode(frame, unit, read_pdu, sizeof(read_pdu));
		ASSERT_EQ(ts_send_socket(fd, frame, flen));
		ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
		ASSERT_EQ(addr, unit);
		ASSERT_EQ(get_be16(resp + 2), 42);
	}

	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuOverTcpPipelinedRequestsWithBaudGetResponses)
{
	/* Acceptance: two pipelined requests 3 ms apart over RTU-over-TCP with
	 * (baud 9600) configured are both answered. TCP read() boundaries must not trigger t1.5. */
	int fd;
	u8 req1[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 req2[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	u8 frame1[MODBUS_RTU_MAX_FRAME], frame2[MODBUS_RTU_MAX_FRAME];
	u8 resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, len1, len2;

	server_start("(baud 9600)",
		     "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 22136)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	len1 = modbus_rtu_encode(frame1, 1, req1, sizeof(req1));
	len2 = modbus_rtu_encode(frame2, 1, req2, sizeof(req2));
	ASSERT(len1 > 0 && len2 > 0);
	ASSERT_EQ(ts_send_socket(fd, frame1, len1));
	usleep(3000);
	ASSERT_EQ(ts_send_socket(fd, frame2, len2));

	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 4660);

	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 22136);

	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST(RtuOverTcpIncompleteFc16SplitIsAnswered)
{
	static const u32 splits[] = { 5, 7, 20 };

	for (u32 c = 0; c < sizeof(splits) / sizeof(splits[0]); c++)
	{
		u32 split_after = splits[c];
		u8 resp[MODBUS_MAX_PDU];
		u8 frame[MODBUS_RTU_MAX_FRAME];
		u8 pdu[6 + 8 * 2];
		u32 plen = 0, flen;
		u8 addr = 0;
		int fd;

		pdu[0] = FC_WRITE_MULTIPLE_REGISTERS;
		put_be16(pdu + 1, 0);
		put_be16(pdu + 3, 8);
		pdu[5] = 16;
		for (u32 i = 0; i < 8; i++)
			put_be16(pdu + 6 + i * 2, (u16)(0x6000 + i));

		/* 600 baud: t3.5 is about 65 ms, so the 90 ms pause crosses one gap and stays inside
		 * the one extra gap window kept for an incomplete frame, even with coarse sleeps. */
		server_start("(baud 600)",
			     "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (count 16) (static 0)))\n");
		fd = connect_port(100, 2000);
		DEFER(ts_defer_close_fd, &fd);
		ASSERT(fd >= 0);
		flen = modbus_rtu_encode(frame, 1, pdu, sizeof(pdu));
		ASSERT(flen > split_after);
		ASSERT_EQ(ts_send_socket(fd, frame, split_after));
		usleep(90000);
		ASSERT_EQ(ts_send_socket(fd, frame + split_after, flen - split_after));
		ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
		ASSERT_EQ(ts_listener_stop(&g_fx));
		ASSERT_EQ(addr == 1 && resp[0] == FC_WRITE_MULTIPLE_REGISTERS);
		ASSERT_EQ(get_be16(resp + 1) == 0 && get_be16(resp + 3) == 8);
	}
}

TEST(RtuOverTcpIncompleteFc08SplitAnswered)
{
	u8 resp[MODBUS_MAX_PDU];
	u8 frame[MODBUS_RTU_MAX_FRAME];
	u8 pdu[] = { FC_DIAGNOSTICS, 0x00, 0x00, 0x12, 0x34 };
	u32 plen = 0, flen;
	u8 addr = 0;
	int fd;

	/* A 100 ms gap keeps the 6 ms pause inside one frame, even with coarse sleeps. */
	server_start("(frame-gap-ms 100)", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	flen = modbus_rtu_encode(frame, 1, pdu, sizeof(pdu));
	ASSERT(flen > 4);
	ASSERT_EQ(ts_send_socket(fd, frame, 4));
	usleep(6000);
	ASSERT_EQ(ts_send_socket(fd, frame + 4, flen - 4));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(ts_listener_stop(&g_fx));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(plen, sizeof(pdu));
	ASSERT_EQ(resp, pdu, sizeof(pdu));
}

TEST(RtuOverTcpTruncatedFrameDoesNotLoseValidRequest)
{
	u8 resp[MODBUS_MAX_PDU];
	u8 good[MODBUS_RTU_MAX_FRAME];
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 trunc[] = { 0x01, FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00 };
	u32 plen = 0, good_len;
	u8 addr = 0;
	int fd;

	server_start("(baud 9600)", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4386)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	good_len = modbus_rtu_encode(good, 1, req, sizeof(req));
	ASSERT_EQ(ts_send_socket(fd, trunc, sizeof(trunc)));
	usleep(10000);
	ASSERT_EQ(ts_send_socket(fd, good, good_len));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(ts_listener_stop(&g_fx));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 4386);
}
