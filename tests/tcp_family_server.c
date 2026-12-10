#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/ascii.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

/* Integration tests for the raw framed TCP modes (rtu-tcp, ascii-tcp) that behave the same
 * modulo framing. Each test runs once per mode (TEST_WITH_ARG, vtest names the failing input);
 * the per-mode framing goes through tcp_mode_t. Mode-specific tests stay in rtu_tcp_server.c and
 * ascii_tcp_server.c. Readiness comes from stderr polling, so no probe client takes a slot. */

enum
{
	FRAME_CAP = MODBUS_ASCII_MAX_FRAME > MODBUS_RTU_MAX_FRAME ? MODBUS_ASCII_MAX_FRAME : MODBUS_RTU_MAX_FRAME
};

typedef struct tcp_mode_t tcp_mode_t;

/** One framed TCP mode: server mode name, config template and framing helpers. */
struct tcp_mode_t
{
	const char*	name;		/* also the config `(transport ...)` value */
	const char*	tmpl;
	const char*	baud;		/* option text the mode used in the broadcast test */
	const char*	disconnect_opts;	/* broadcast-execute exists only for RTU */
	u32		(*encode)(u8* buf, u8 addr, const u8* pdu, u32 pdu_len);
	bool		(*recv_frame)(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms);
};

static ts_server_t g_fx = {
	.pid		= -1,
	.master_fd	= -1,
	.probe_family	= AF_INET,
	.flags		= TS_CAPTURE_STDERR | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
	.label		= "tcp-family test",
	.ready_needle	= "listening on"
};

static bool
recv_rtu(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	return ts_rtu_recv(fd, addr, pdu, pdu_len, timeout_ms, true);
}

static bool
recv_ascii(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	return ts_ascii_recv_response(fd, addr, pdu, pdu_len, timeout_ms, true);
}

static tcp_mode_t k_rtu = {
	"rtu-tcp", "/tmp/elk-rtutcp-XXXXXX", "(baud 9600)", "(seed 1) (broadcast-execute on)", modbus_rtu_encode, recv_rtu
};
static tcp_mode_t k_ascii = {
	"ascii-tcp", "/tmp/elk-asciitcp-XXXXXX", "", "(seed 1)", modbus_ascii_encode, recv_ascii
};

static void
server_start(const tcp_mode_t* m, const char* options, const char* devices)
{
	ASSERT_EQ(ts_listener_start(&g_fx, m->name, "127.0.0.1", AF_INET, m->tmpl, options, devices));
}

static int
connect_port(void)
{
	return ts_connect_loopback(g_fx.probe_port, AF_INET, 2000);
}

/* Encodes one request and sends it. */
static void
send_req(const tcp_mode_t* m, int fd, u8 unit, const u8* pdu, u32 pdu_len)
{
	u8 frame[FRAME_CAP];
	u32 len = m->encode(frame, unit, pdu, pdu_len);

	ASSERT(len > 0);
	ASSERT_EQ(ts_send_socket(fd, frame, len));
}

/* Checks one read-holding answer already on the wire. */
static void
expect_read_answer(const tcp_mode_t* m, int fd, u8 unit, u16 want)
{
	u8 pdu[MODBUS_MAX_PDU], addr = 0;
	u32 pdu_len = 0;

	ASSERT_EQ(m->recv_frame(fd, &addr, pdu, &pdu_len, 2000));
	ASSERT_EQ(addr, unit);
	ASSERT_EQ(pdu[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(pdu_len, 4);
	ASSERT_EQ(get_be16(pdu + 2), want);
}

/* Reads holding register `reg` of `unit` and checks the answer. */
static void
expect_read(const tcp_mode_t* m, int fd, u8 unit, u16 reg, u16 want)
{
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0x00, 0x01 };

	put_be16(req + 1, reg);
	send_req(m, fd, unit, req, sizeof(req));
	expect_read_answer(m, fd, unit, want);
}

TEST_WITH_ARG(TcpFamilyWriteThenRead, _m)
{
	const tcp_mode_t* m = _m;
	u8 write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x01, 0x00, 0x2A };
	u8 pdu[MODBUS_MAX_PDU], addr = 0;
	u32 pdu_len = 0;
	int fd;

	server_start(m, "", "(device \"dev-7\" (id (modbus 7)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	expect_read(m, fd, 7, 0, 4660);
	send_req(m, fd, 7, write_pdu, sizeof(write_pdu));
	ASSERT_EQ(m->recv_frame(fd, &addr, pdu, &pdu_len, 2000));
	ASSERT_EQ(addr, 7);
	ASSERT_EQ(pdu[0], FC_WRITE_SINGLE_REGISTER);
	expect_read(m, fd, 7, 1, 42);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyUnknownUnitGetsNoResponse, _m)
{
	const tcp_mode_t* m = _m;
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 pdu[MODBUS_MAX_PDU], addr = 0;
	u32 pdu_len = 0;
	int fd;

	server_start(m, "", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	send_req(m, fd, 99, req, sizeof(req));
	ASSERT_EQ(m->recv_frame(fd, &addr, pdu, &pdu_len, 250), false);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyBroadcastIsSilentAndNotExecuted, _m)
{
	const tcp_mode_t* m = _m;
	u8 write_req[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x00, 0x2A };
	u8 pdu[MODBUS_MAX_PDU], addr = 0;
	u32 pdu_len = 0;
	int fd;

	server_start(m, m->baud, "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	send_req(m, fd, 0, write_req, sizeof(write_req));
	ASSERT_EQ(m->recv_frame(fd, &addr, pdu, &pdu_len, 250), false);
	expect_read(m, fd, 1, 0, 0);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyHalfCloseAfterRequestSendsResponse, _m)
{
	/* The client half-closes right after the request: the immediate and the
	 * delayed (fault) response must both arrive before the server closes. */
	const tcp_mode_t* m = _m;
	static const struct { const char* fault; u32 min_elapsed_ms; } cases[] = {
		{ "", 0 },
		{ "  (fault (kind delay) (delay-ms 200) (percent 100))", 180 },
	};

	for (u32 c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
	{
		char devices[224];
		u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
		u64 start;
		int fd;

		snprintf(devices, sizeof(devices), "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)) %s)\n",
			 cases[c].fault);
		server_start(m, "", devices);
		fd = connect_port();
		DEFER(ts_defer_close_fd, &fd);
		ASSERT(fd >= 0);

		start = (u64)os_now_ms();
		send_req(m, fd, 1, req, sizeof(req));
		ASSERT_EQ(shutdown(fd, SHUT_WR), 0);
		expect_read_answer(m, fd, 1, 4660);
		ASSERT_EQ(os_now_ms() - start >= cases[c].min_elapsed_ms);
		ASSERT_EQ(ts_wait_eof(fd, 2000));

		ASSERT_EQ(ts_listener_stop(&g_fx));
	}
}

TEST_WITH_ARG(TcpFamilyFragmentedRequest, _m)
{
	const tcp_mode_t* m = _m;
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frame[FRAME_CAP];
	u32 len;
	int fd;

	server_start(m, "", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	len = m->encode(frame, 1, req, sizeof(req));
	for (u32 i = 0; i < len; i++)
	{
		ASSERT_EQ(ts_send_socket(fd, frame + i, 1));
		usleep(2000);
	}
	expect_read_answer(m, fd, 1, 4660);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyPipelinedRequestsAnsweredInOrder, _m)
{
	const tcp_mode_t* m = _m;
	u8 req1[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 req2[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	u8 all[FRAME_CAP * 2];
	u32 len1, len2;
	int fd;

	server_start(m, "", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 22136)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	len1 = m->encode(all, 1, req1, sizeof(req1));
	len2 = m->encode(all + len1, 1, req2, sizeof(req2));
	ASSERT(len1 > 0 && len2 > 0);
	ASSERT_EQ(ts_send_socket(fd, all, len1 + len2));

	expect_read_answer(m, fd, 1, 4660);
	expect_read_answer(m, fd, 1, 22136);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyDelayedFaultDoesNotExpireQueuedFrame, _m)
{
	/* The second frame waits behind a >1 s delayed response. Its byte idle
	 * time exceeds the partial-frame timeout, but it is complete and intact. */
	const tcp_mode_t* m = _m;
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 frames[FRAME_CAP * 2], pdu[MODBUS_MAX_PDU], addr = 0;
	u32 len1, len2, pdu_len = 0;
	u64 start_ms, first_resp_ms, second_resp_ms;
	int fd;

	server_start(m, "", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 42)) (fault (kind delay) (delay-ms 1200) (percent 100)))");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	len1 = m->encode(frames, 1, req, sizeof(req));
	len2 = m->encode(frames + len1, 1, req, sizeof(req));
	ASSERT(len1 > 0 && len2 > 0);
	start_ms = (u64)os_now_ms();
	ASSERT_EQ(ts_send_socket(fd, frames, len1 + len2));

	ASSERT_EQ(m->recv_frame(fd, &addr, pdu, &pdu_len, 3000));
	first_resp_ms = (u64)os_now_ms();
	ASSERT_EQ(first_resp_ms - start_ms >= 1100 && get_be16(pdu + 2) == 42);
	ASSERT_EQ(m->recv_frame(fd, &addr, pdu, &pdu_len, 3000));
	second_resp_ms = (u64)os_now_ms();
	ASSERT_EQ(addr == 1 && get_be16(pdu + 2) == 42);
	ASSERT_EQ(second_resp_ms - first_resp_ms >= 1000 && second_resp_ms - first_resp_ms < 1600);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyDropFaultStillAppliesWrites, _m)
{
	const tcp_mode_t* m = _m;
	u8 write_pdu[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x04, 0xD2 }; /* 1234 */
	u8 read_pdu[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0;
	bool dropped = false;
	bool seen = false;
	int fd;

	server_start(m, "(seed 1)",
		     "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)) (fault (kind drop) (percent 50)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	for (u32 i = 0; i < 40 && !dropped; i++)
	{
		send_req(m, fd, 1, write_pdu, sizeof(write_pdu));
		dropped = !m->recv_frame(fd, &addr, resp, &plen, 120);
	}
	ASSERT_EQ(dropped);

	/* A write reply slower than the timeout above (a loaded host) can still arrive here:
	 * skip anything that is not the read reply. */
	for (u32 i = 0; i < 40 && !seen; i++)
	{
		send_req(m, fd, 1, read_pdu, sizeof(read_pdu));
		while (m->recv_frame(fd, &addr, resp, &plen, 300))
		{
			if (resp[0] != FC_READ_HOLDING_REGISTERS)
				continue;
			ASSERT_EQ(get_be16(resp + 2), 1234);
			seen = true;
			break;
		}
	}
	ASSERT(seen && "did not observe write effect through drop fault");
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyLargeFc16Frame, _m)
{
	/* Max-size FC16 request (123 registers). */
	const tcp_mode_t* m = _m;
	u8 req_pdu[1 + 2 + 2 + 1 + 123 * 2];
	u8 resp[MODBUS_MAX_PDU], addr = 0;
	u32 plen = 0;
	int fd;

	server_start(m, "", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (count 125) (static 0)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	req_pdu[0] = FC_WRITE_MULTIPLE_REGISTERS;
	put_be16(req_pdu + 1, 0);
	put_be16(req_pdu + 3, 123);
	req_pdu[5] = 246;
	for (u32 i = 0; i < 123; i++)
		put_be16(req_pdu + 6 + i * 2, (u16)(0x2000 + i));
	send_req(m, fd, 1, req_pdu, sizeof(req_pdu));
	ASSERT_EQ(m->recv_frame(fd, &addr, resp, &plen, 2000));
	ASSERT_EQ(resp[0], FC_WRITE_MULTIPLE_REGISTERS);
	ASSERT_EQ(get_be16(resp + 3), 123);

	expect_read(m, fd, 1, 122, 0x2000 + 122);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyDisconnectFaultClosesConnection, _m)
{
	const tcp_mode_t* m = _m;
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 pdu[MODBUS_MAX_PDU], addr = 0;
	u32 pdu_len = 0;
	int fd;

	server_start(m, m->disconnect_opts,
		     "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 5)) (fault (kind disconnect) (percent 100)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* Broadcast and unknown units are silent even when a device has a disconnect fault. */
	send_req(m, fd, 0, req, sizeof(req));
	ASSERT_EQ(ts_no_data(fd, 250));
	send_req(m, fd, 99, req, sizeof(req));
	ASSERT_EQ(ts_no_data(fd, 250));

	send_req(m, fd, 1, req, sizeof(req));
	ASSERT_EQ(ts_wait_eof(fd, 2000));
	ASSERT_EQ(!m->recv_frame(fd, &addr, pdu, &pdu_len, 200));
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyIdleTimeoutClosesConnection, _m)
{
	const tcp_mode_t* m = _m;
	int fd, probe;

	server_start(m, "(idle-timeout-ms 100)",
		     "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 5)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	expect_read(m, fd, 1, 0, 5);
	ASSERT_EQ(ts_wait_eof(fd, 2000));

	/* Server should still accept a new connection after idle close. */
	probe = connect_port();
	DEFER(ts_defer_close_fd, &probe);
	ASSERT(probe >= 0);
	expect_read(m, probe, 1, 0, 5);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

TEST_WITH_ARG(TcpFamilyAnyUnitDeviceAnswersWithTheRequestAddress, _m)
{
	const tcp_mode_t* m = _m;
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	int fd;

	server_start(m, "", "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)))\n(device \"dev-2\" (id (modbus 2)) (any-unit on) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n");
	fd = connect_port();
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* exact match wins */
	expect_read(m, fd, 1, 0, 11);
	/* any other address reaches the any-unit device but is answered with the request address */
	expect_read(m, fd, 77, 0, 22);

	/* broadcast and the reserved addresses stay silent */
	send_req(m, fd, 0, req, sizeof(req));
	ASSERT_EQ(ts_no_data(fd, 250));
	send_req(m, fd, 250, req, sizeof(req));
	ASSERT_EQ(ts_no_data(fd, 250));

	expect_read(m, fd, 2, 0, 22);
	ASSERT_EQ(ts_listener_stop(&g_fx));
}

SETUP_SUITE()
{
#define FOR_MODES(t)                         \
	do                                   \
	{                                    \
		TEST_INPUT_PTR(t, &k_rtu);   \
		TEST_INPUT_PTR(t, &k_ascii); \
	} while (0)
	FOR_MODES(TcpFamilyWriteThenRead);
	FOR_MODES(TcpFamilyUnknownUnitGetsNoResponse);
	FOR_MODES(TcpFamilyBroadcastIsSilentAndNotExecuted);
	FOR_MODES(TcpFamilyHalfCloseAfterRequestSendsResponse);
	FOR_MODES(TcpFamilyFragmentedRequest);
	FOR_MODES(TcpFamilyPipelinedRequestsAnsweredInOrder);
	FOR_MODES(TcpFamilyDelayedFaultDoesNotExpireQueuedFrame);
	FOR_MODES(TcpFamilyDropFaultStillAppliesWrites);
	FOR_MODES(TcpFamilyLargeFc16Frame);
	FOR_MODES(TcpFamilyDisconnectFaultClosesConnection);
	FOR_MODES(TcpFamilyIdleTimeoutClosesConnection);
	FOR_MODES(TcpFamilyAnyUnitDeviceAnswersWithTheRequestAddress);
#undef FOR_MODES
}
