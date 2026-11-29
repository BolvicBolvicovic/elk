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
send_all_fd(int fd, const u8* buf, u32 len)
{
	return ts_send_socket(fd, buf, len);
}

static bool
recv_rtu_resp(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	return ts_rtu_recv(fd, addr, pdu, pdu_len, timeout_ms, true);
}

static bool
wait_for_eof_fd(int fd, u32 timeout_ms)
{
	return ts_wait_eof(fd, timeout_ms);
}

static void
write_cfg_with_bind(const char* bind, const char* server_options, const char* devices)
{
	char config[2048];
	int  n;

	n = snprintf(config, sizeof(config),
		     "(server (mode rtu-tcp) (port %u) (bind \"%s\") %s)\n%s\n",
		     g_fx.probe_port, bind ? bind : "127.0.0.1",
		     server_options ? server_options : "", devices);
	ASSERT(n > 0 && (size_t)n < sizeof(config));
	ASSERT_EQ(ts_write_config(&g_fx, "/tmp/mogbus-rtutcp-XXXXXX", config));
}

static void
write_cfg(const char* server_options, const char* devices)
{
	write_cfg_with_bind("127.0.0.1", server_options, devices);
}

static void
server_start_with_bind(const char* bind, int family, const char* server_options,
		       const char* devices)
{
	const char* bin = getenv("MOGBUS_BIN");
	char*       argv[3];

	DEFER(ts_defer_server_cleanup, &g_fx);
	g_fx.probe_port   = ts_free_port();
	g_fx.probe_family = family;
	ASSERT(g_fx.probe_port != 0);
	write_cfg_with_bind(bind, server_options, devices);

	argv[0] = (char*)(bin ? bin : "./mogbus");
	argv[1] = g_fx.config;
	argv[2] = NULL;
	ASSERT_EQ(ts_server_start(&g_fx, argv));
}

static void
server_start(const char* server_options, const char* devices)
{
	server_start_with_bind("127.0.0.1", AF_INET, server_options, devices);
}

static void
server_start_v6(const char* server_options, const char* devices)
{
	server_start_with_bind("::1", AF_INET6, server_options, devices);
}

static int
connect_port(u32 tries, u32 timeout_ms)
{
	(void)tries;	/* readiness is established by stderr polling at startup */
	return ts_connect_loopback(g_fx.probe_port, AF_INET, timeout_ms);
}

static int
connect_port_v6(u32 tries, u32 timeout_ms)
{
	(void)tries;
	return ts_connect_loopback(g_fx.probe_port, AF_INET6, timeout_ms);
}

static void
server_stop(void)
{
	ASSERT_EQ(ts_server_stop(&g_fx));
	g_fx.probe_port = 0;
}

SETUP_SUITE()
{
	(void)_ss_arena;
}

TEST(RtuOverTcpWriteThenRead)
{
	int fd;
	u8 write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x01, 0x00, 0x2A };
	u8 read_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device (unit-id 7)\n"
		     "  (holding 0 (static 0))\n"
		     "  (holding 1 (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 7, write_pdu, sizeof(write_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 7);
	ASSERT_EQ(resp[0], FC_WRITE_SINGLE_REGISTER);

	flen = modbus_rtu_encode(frame, 7, read_pdu, sizeof(read_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 42);

	server_stop();
}

TEST(RtuOverTcpBadCrcGetsNoResponse)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device (unit-id 1) (holding 0 (static 1)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	frame[flen - 1] ^= 0xFF;
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 250), false);

	server_stop();
}

TEST(RtuOverTcpUnknownUnitGetsNoResponse)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device (unit-id 1) (holding 0 (static 1)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 99, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 250), false);

	server_stop();
}

TEST(RtuOverTcpBroadcastGetsNoResponse)
{
	int fd;
	u8 req_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("(baud 9600)", "(device (unit-id 1) (holding 0 (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 0, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 250), false);

	server_stop();
}

TEST(RtuOverTcpBroadcastExecuteWritesAllDevicesWithoutResponse)
{
	int fd;
	u8 write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x00, 0x2A };
	u8 read_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("(broadcast-execute on)",
		     "(device (unit-id 1) (holding 0 (static 0)))\n"
		     "(device (unit-id 2) (holding 0 (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 0, write_pdu, sizeof(write_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 250), false);

	for (u8 unit = 1; unit <= 2; unit++)
	{
		flen = modbus_rtu_encode(frame, unit, read_pdu, sizeof(read_pdu));
		ASSERT_EQ(send_all_fd(fd, frame, flen));
		ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
		ASSERT_EQ(addr, unit);
		ASSERT_EQ(get_be16(resp + 2), 42);
	}

	server_stop();
}

TEST(RtuOverTcpHalfCloseAfterRequestSendsResponse)
{
	/* The client half-closes right after the request: the immediate and the
	 * delayed (fault) response must both arrive before the server closes. */
	static const struct { const char* fault; u32 min_elapsed_ms; } cases[] = {
		{ "", 0 },
		{ "  (fault (kind delay) (delay-ms 200) (percent 100))", 180 },
	};

	for (u32 c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
	{
		char devices[160];
		u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
		u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
		u32 plen = 0, flen;
		u64 start;
		int fd;

		snprintf(devices, sizeof(devices), "(device (unit-id 1)\n  (holding 0 (static 4660))\n%s)\n",
			 cases[c].fault);
		server_start("", devices);
		fd = connect_port(100, 2000);
		DEFER(ts_defer_close_fd, TS_FD(fd));
		ASSERT(fd >= 0);

		flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
		ASSERT(flen > 0);
		start = (u64)os_now_ms();
		ASSERT_EQ(send_all_fd(fd, frame, flen));
		ASSERT_EQ(shutdown(fd, SHUT_WR), 0);
		ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
		ASSERT_EQ(os_now_ms() - start >= cases[c].min_elapsed_ms);
		ASSERT_EQ(addr == 1 && resp[0] == FC_READ_HOLDING_REGISTERS && plen == 4);
		ASSERT_EQ(get_be16(resp + 2), 4660);
		ASSERT_EQ(wait_for_eof_fd(fd, 2000));

		server_stop();
	}
}

TEST(RtuOverTcpFragmentedRequest)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device (unit-id 1) (holding 0 (static 4660)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	for (u32 i = 0; i < flen; i++)
	{
		ASSERT_EQ(send_all_fd(fd, frame + i, 1));
		usleep(2000);
	}
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 4660);

	server_stop();
}

TEST(RtuOverTcpPipelinedRequests)
{
	int fd;
	u8 req1[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 req2[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	u8 frame1[MODBUS_RTU_MAX_FRAME], frame2[MODBUS_RTU_MAX_FRAME];
	u8 all[MODBUS_RTU_MAX_FRAME * 2], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, len1, len2;

	server_start("", "(device (unit-id 1)\n"
		     "  (holding 0 (static 4660))\n"
		     "  (holding 1 (static 22136)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	len1 = modbus_rtu_encode(frame1, 1, req1, sizeof(req1));
	len2 = modbus_rtu_encode(frame2, 1, req2, sizeof(req2));
	memcpy(all, frame1, len1);
	memcpy(all + len1, frame2, len2);
	ASSERT_EQ(send_all_fd(fd, all, len1 + len2));

	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 4660);
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 22136);

	server_stop();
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
		     "(device (unit-id 1)\n"
		     "  (holding 0 (static 4660))\n"
		     "  (holding 1 (static 22136)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	len1 = modbus_rtu_encode(frame1, 1, req1, sizeof(req1));
	len2 = modbus_rtu_encode(frame2, 1, req2, sizeof(req2));
	ASSERT(len1 > 0 && len2 > 0);
	ASSERT_EQ(send_all_fd(fd, frame1, len1));
	usleep(3000);
	ASSERT_EQ(send_all_fd(fd, frame2, len2));

	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 4660);

	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 22136);

	server_stop();
}

TEST(RtuOverTcpDropFaultStillAppliesWrites)
{
	int fd;
	u8 write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x04, 0xD2 }; /* 1234 */
	u8 read_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;
	bool dropped = false;
	bool seen = false;

	server_start("(seed 1)",
		     "(device (unit-id 1) (holding 0 (static 0))\n"
		     "  (fault (kind drop) (percent 50)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	for (u32 i = 0; i < 40 && !dropped; i++)
	{
		flen = modbus_rtu_encode(frame, 1, write_pdu, sizeof(write_pdu));
		ASSERT_EQ(send_all_fd(fd, frame, flen));
		dropped = !recv_rtu_resp(fd, &addr, resp, &plen, 120);
	}
	ASSERT_EQ(dropped);

	/* A write reply slower than the timeout above (a loaded host) can still arrive here:
	 * skip anything that is not the read reply. */
	for (u32 i = 0; i < 40 && !seen; i++)
	{
		flen = modbus_rtu_encode(frame, 1, read_pdu, sizeof(read_pdu));
		ASSERT_EQ(send_all_fd(fd, frame, flen));
		while (recv_rtu_resp(fd, &addr, resp, &plen, 300))
		{
			if (resp[0] != FC_READ_HOLDING_REGISTERS)
				continue;
			ASSERT_EQ(get_be16(resp + 2), 1234);
			seen = true;
			break;
		}
	}
	ASSERT(seen && "did not observe write effect through drop fault");
	server_stop();
}

TEST(RtuOverTcpLargeFc16Frame)
{
	/* Max-size FC16 request (123 registers) over RTU-over-TCP. */
	int fd;
	u8 req_pdu[1 + 2 + 2 + 1 + 123 * 2];
	u8 read_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x7A, 0x00, 0x01 }; /* reg 122 */
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device (unit-id 1) (holding 0 (count 125) (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	req_pdu[0] = FC_WRITE_MULTIPLE_REGISTERS;
	put_be16(req_pdu + 1, 0);
	put_be16(req_pdu + 3, 123);
	req_pdu[5] = 246;
	for (u32 i = 0; i < 123; i++)
		put_be16(req_pdu + 6 + i * 2, (u16)(0x2000 + i));
	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	ASSERT(flen > 0);
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(resp[0], FC_WRITE_MULTIPLE_REGISTERS);
	ASSERT_EQ(get_be16(resp + 3), 123);

	flen = modbus_rtu_encode(frame, 1, read_pdu, sizeof(read_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(get_be16(resp + 2), 0x2000 + 122);

	server_stop();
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

		server_start("(baud 9600)",
			     "(device (unit-id 1) (holding 0 (count 16) (static 0)))\n");
		fd = connect_port(100, 2000);
		DEFER(ts_defer_close_fd, TS_FD(fd));
		ASSERT(fd >= 0);
		flen = modbus_rtu_encode(frame, 1, pdu, sizeof(pdu));
		ASSERT(flen > split_after);
		ASSERT_EQ(send_all_fd(fd, frame, split_after));
		usleep(6000);
		ASSERT_EQ(send_all_fd(fd, frame + split_after, flen - split_after));
		ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
		server_stop();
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

	server_start("", "(device (unit-id 1) (holding 0 (static 0)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);
	flen = modbus_rtu_encode(frame, 1, pdu, sizeof(pdu));
	ASSERT(flen > 4);
	ASSERT_EQ(send_all_fd(fd, frame, 4));
	usleep(6000);
	ASSERT_EQ(send_all_fd(fd, frame + 4, flen - 4));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	server_stop();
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

	server_start("(baud 9600)", "(device (unit-id 1) (holding 0 (static 4386)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);
	good_len = modbus_rtu_encode(good, 1, req, sizeof(req));
	ASSERT_EQ(send_all_fd(fd, trunc, sizeof(trunc)));
	usleep(10000);
	ASSERT_EQ(send_all_fd(fd, good, good_len));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	server_stop();
	ASSERT_EQ(addr, 1);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(get_be16(resp + 2), 4386);
}

TEST(RtuOverTcpDisconnectFaultClosesConnection)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("(seed 1) (broadcast-execute on)",
		     "(device (unit-id 1) (holding 0 (static 5))\n"
		     "  (fault (kind disconnect) (percent 100)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	/* Broadcast and unknown units are silent even when a device has a disconnect fault. */
	flen = modbus_rtu_encode(frame, 0, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(ts_no_data(fd, 250));
	flen = modbus_rtu_encode(frame, 99, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(ts_no_data(fd, 250));

	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(wait_for_eof_fd(fd, 2000));
	ASSERT_EQ(!recv_rtu_resp(fd, &addr, resp, &plen, 200));
	server_stop();
}

TEST(RtuOverTcpIdleTimeoutClosesConnection)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;
	int probe;

	server_start("(idle-timeout-ms 100)",
		     "(device (unit-id 1) (holding 0 (static 5)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(wait_for_eof_fd(fd, 2000));

	/* Server should still accept a new connection after idle close. */
	probe = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(probe));
	ASSERT(probe >= 0);
	ASSERT_EQ(send_all_fd(probe, frame, flen));
	ASSERT_EQ(recv_rtu_resp(probe, &addr, resp, &plen, 2000));
	ASSERT_EQ(get_be16(resp + 2), 5);

	server_stop();
}

TEST(RtuOverTcpAnyUnitDeviceAnswersWithTheRequestAddress)
{
	int fd;
	u8 req_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[MODBUS_RTU_MAX_FRAME], resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0, flen;

	server_start("", "(device (unit-id 1) (holding 0 (static 11)))\n"
			 "(device (unit-id 2) (any-unit on) (holding 0 (static 22)))\n");
	fd = connect_port(100, 2000);
	DEFER(ts_defer_close_fd, TS_FD(fd));
	ASSERT(fd >= 0);

	/* exact match wins; recv_rtu_resp verifies the CRC */
	flen = modbus_rtu_encode(frame, 1, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr == 1 && get_be16(resp + 2) == 11);

	/* any other address reaches the any-unit device but is answered with the request address */
	flen = modbus_rtu_encode(frame, 77, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr == 77 && plen == 4 && get_be16(resp + 2) == 22);

	/* broadcast and the reserved addresses stay silent */
	flen = modbus_rtu_encode(frame, 0, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(ts_no_data(fd, 250));
	flen = modbus_rtu_encode(frame, 250, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(ts_no_data(fd, 250));

	flen = modbus_rtu_encode(frame, 2, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(send_all_fd(fd, frame, flen));
	ASSERT_EQ(recv_rtu_resp(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(addr == 2 && get_be16(resp + 2) == 22);

	server_stop();
}
