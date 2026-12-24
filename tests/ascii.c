#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_support.h"
#include "modbus/ascii.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "proto/ascii_server.h"
#include "proto/proto_common.h"
#include "device/device.h"
#include "os/os_time.h"
#include "vlib/arena.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

TEST(AsciiLrcIsTwosComplementSum)
{
	static const struct {
		u8	frame[6];
		u32	len;
		u8	lrc;
	} cases[] = {
		{ { 0x01, 0x03, 0x00, 0x00, 0x00, 0x0A }, 6, 0xF2 },	/* Modbus ASCII spec example */
		{ { 0x01, 0x03, 0x00, 0x00, 0x00, 0x01 }, 6, 0xFB },
		{ { 0x01, 0x03, 0x00, 0x00, 0x00, 0x01 }, 0, 0x00 },
	};

	for (u32 i = 0; i < ARRAY_COUNT(cases); i++)
		ASSERT_EQ(modbus_ascii_lrc(cases[i].frame, cases[i].len), cases[i].lrc);
}

TEST(AsciiEncodeBuildsUppercaseFrame)
{
	const u8 pdu[] = { 0x03, 0x00, 0x00, 0x00, 0x01 };
	const char expected[] = ":010300000001FB\r\n";
	u8 buf[MODBUS_ASCII_MAX_FRAME];
	u32 len = modbus_ascii_encode(buf, 0x01, pdu, sizeof(pdu));

	ASSERT_EQ(len, sizeof(expected) - 1);
	ASSERT_EQ(buf, expected, len);
}

TEST(AsciiEncodeRejectsEmptyAndOversizedPdu)
{
	u8 pdu[MODBUS_MAX_PDU + 1];
	u8 buf[MODBUS_ASCII_MAX_FRAME + 4];

	memset(pdu, 0, sizeof(pdu));
	ASSERT_EQ(modbus_ascii_encode(buf, 1, pdu, 0), 0);
	ASSERT_EQ(modbus_ascii_encode(buf, 1, pdu, sizeof(pdu)), 0);
}

TEST(AsciiCorruptLrcChangesLrcAndKeepsUppercaseHex)
{
	const u8	pdu[] = { 0x03, 0x00, 0x00, 0x00, 0x01 };
	u8		frame[MODBUS_ASCII_MAX_FRAME];
	u8		decoded[MODBUS_MAX_PDU + 2];
	const u8*	out = NULL;
	u8		addr = 0;
	u8		old_low = 0;
	u32		pdu_len = 0;
	u32		len = modbus_ascii_encode(frame, 0x01, pdu, sizeof(pdu));

	ASSERT_EQ(len, 17);
	old_low = frame[len - 3];
	modbus_ascii_corrupt_lrc(frame, len);
	ASSERT_EQ(frame[len - 3] != old_low);
	ASSERT_EQ(frame[len - 3], (u8)(old_low + 1));
	ASSERT_EQ(frame[0] == ':' && frame[len - 2] == '\r' && frame[len - 1] == '\n');
	for (u32 i = 1; i + 2 < len; i++)
	{
		ASSERT_EQ((frame[i] >= '0' && frame[i] <= '9') ||
			  (frame[i] >= 'A' && frame[i] <= 'F'));
	}
	ASSERT_FAILURE(modbus_ascii_decode(frame, len, decoded, &addr, &out, &pdu_len));
}

TEST(AsciiCorruptLrcCyclesNineAndFifteen)
{
	u8	nine[]    = ":0009\r\n";
	u8	fifteen[] = ":000F\r\n";
	u8	zero[]    = ":0000\r\n";
	u8	letter[]  = ":000A\r\n";
	u8	short_frame[] = ":0\r\n";

	modbus_ascii_corrupt_lrc(nine, sizeof(nine) - 1);
	ASSERT_EQ(nine[4], 'A');
	modbus_ascii_corrupt_lrc(fifteen, sizeof(fifteen) - 1);
	ASSERT_EQ(fifteen[4], '0');
	modbus_ascii_corrupt_lrc(zero, sizeof(zero) - 1);
	ASSERT_EQ(zero[4], '1');
	modbus_ascii_corrupt_lrc(letter, sizeof(letter) - 1);
	ASSERT_EQ(letter[4], 'B');

	modbus_ascii_corrupt_lrc(short_frame, sizeof(short_frame) - 1);
	ASSERT_EQ(short_frame[1], '0');
}

TEST(AsciiPendingResponseBufferHoldsMaximumFrame)
{
	pending_response_t pending = { 0 };
	u8		pdu[MODBUS_MAX_PDU];
	u8		decoded[MODBUS_MAX_PDU + 2];
	const u8*	out = NULL;
	u8		addr = 0;
	u32		pdu_len = 0;
	u32		len = 0;

	/* ASCII hex encoding makes this frame about twice the RTU maximum. */
	ASSERT_EQ(sizeof(pending.buf) >= MODBUS_ASCII_MAX_FRAME);
	for (u32 i = 0; i < sizeof(pdu); i++)
		pdu[i] = (u8)(i * 7 + 0x31);
	len = modbus_ascii_encode(pending.buf, 0x5A, pdu, sizeof(pdu));
	ASSERT_EQ(len, MODBUS_ASCII_MAX_FRAME);
	ASSERT_EQ(modbus_ascii_decode(pending.buf, len, decoded, &addr, &out, &pdu_len));
	ASSERT_EQ(addr, 0x5A);
	ASSERT_EQ(pdu_len, MODBUS_MAX_PDU);
	ASSERT_EQ(out, pdu, sizeof(pdu));

	pending.active = true;
	pending.len    = len;
	pending.sent   = 11;
	pending.due_ms = 1234;
	pending_response_clear(&pending);
	ASSERT_EQ(!pending.active && pending.len == 0 && pending.sent == 0 && pending.due_ms == 0);
}

TEST(AsciiDecodeRoundTrip)
{
	const u8 pdu[] = { 0x10, 0x00, 0x01, 0x00, 0x02, 0x04, 0x00, 0x0A, 0x01, 0x02 };
	u8 buf[MODBUS_ASCII_MAX_FRAME];
	u8 decoded[MODBUS_MAX_PDU + 2];
	u8 addr = 0;
	const u8* out = NULL;
	u32 out_size = 0;
	u32 frame_len = modbus_ascii_encode(buf, 0x11, pdu, sizeof(pdu));

	ASSERT_SUCCESS(modbus_ascii_decode(buf, frame_len, decoded, &addr, &out, &out_size));
	ASSERT_EQ(addr, 0x11);
	ASSERT_EQ(out_size, sizeof(pdu));
	ASSERT_EQ(out, pdu, sizeof(pdu));
}

TEST(AsciiDecodeAcceptsLowercaseHex)
{
	const char frame[] = ":010300000001fb\r\n";
	u8 decoded[MODBUS_MAX_PDU + 2];
	u8 addr = 0;
	const u8* pdu = NULL;
	u32 pdu_len = 0;

	ASSERT_SUCCESS(modbus_ascii_decode((const u8*)frame, sizeof(frame) - 1,
					   decoded, &addr, &pdu, &pdu_len));
	ASSERT_EQ(addr == 1 && pdu_len == 5);
	ASSERT_EQ(pdu[0] == 0x03 && get_be16(pdu + 3) == 1);
}

TEST(AsciiDecodeRejectsBadLrc)
{
	const char frame[] = ":010300000001FA\r\n";
	u8 decoded[MODBUS_MAX_PDU + 2];
	u8 addr = 0;
	const u8* pdu = NULL;
	u32 pdu_len = 0;

	ASSERT_FAILURE(modbus_ascii_decode((const u8*)frame, sizeof(frame) - 1,
					   decoded, &addr, &pdu, &pdu_len));
}

TEST(AsciiDecodeRejectsMalformedFrames)
{
	struct
	{
		const char*	name;
		const char*	frame;
	} cases[] = {
		{ "no colon",      "010300000001FB\r\n" },
		{ "no crlf",       ":010300000001FB\rX" },
		{ "wrong order",   ":010300000001FB\n\r" },
		{ "odd hex count", ":01030000001FB\r\n" },
		{ "bad hex digit", ":01G300000001FB\r\n" },
		{ "too short",     ":01FF\r\n" },
	};
	u8 decoded[MODBUS_MAX_PDU + 2];
	u8 addr = 0;
	const u8* pdu = NULL;
	u32 pdu_len = 0;

	for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		bool ok = modbus_ascii_decode((const u8*)cases[i].frame,
					      (u32)strlen(cases[i].frame),
					      decoded, &addr, &pdu, &pdu_len);

		ASSERT_FAILURE(ok);
	}
}

TEST(AsciiDecodeRejectsOversizedFrame)
{
	u8 frame[MODBUS_ASCII_MAX_FRAME + 1];
	u8 decoded[MODBUS_MAX_PDU + 2];
	u8 addr = 0;
	const u8* pdu = NULL;
	u32 pdu_len = 0;

	memset(frame, '0', sizeof(frame));
	frame[0] = ':';
	frame[sizeof(frame) - 2] = '\r';
	frame[sizeof(frame) - 1] = '\n';
	ASSERT_FAILURE(modbus_ascii_decode(frame, sizeof(frame), decoded,
					  &addr, &pdu, &pdu_len));
}

TEST(AsciiScanFindsCompleteFrameAndPartial)
{
	const char frame[] = ":010300000001FB\r\n";
	u32 len = 0;

	ASSERT_EQ(modbus_ascii_scan((const u8*)frame, sizeof(frame) - 1, &len),
		  MODBUS_ASCII_SCAN_FRAME);
	ASSERT_EQ(len, sizeof(frame) - 1);
	ASSERT_EQ(modbus_ascii_scan((const u8*)frame, sizeof(frame) - 3, &len),
		  MODBUS_ASCII_SCAN_NONE);
}

TEST(AsciiScanWaitsForLfAfterCr)
{
	const char	frame[] = ":010300000001FB\r\n";
	u32		flen = sizeof(frame) - 1;
	u32		len = 0;

	/* A split before CR or between CR and LF must not discard the frame. */
	ASSERT_EQ(modbus_ascii_scan((const u8*)frame, flen - 2, &len), MODBUS_ASCII_SCAN_NONE);
	ASSERT_EQ(modbus_ascii_scan((const u8*)frame, flen - 1, &len), MODBUS_ASCII_SCAN_NONE);

	/* One byte at a time: no partial prefix is a discard, and the last byte
	 * completes the frame. */
	for (u32 n = 1; n <= flen; n++)
	{
		modbus_ascii_scan_t scan = modbus_ascii_scan((const u8*)frame, n, &len);

		if (n < flen)
			ASSERT_EQ(scan, MODBUS_ASCII_SCAN_NONE);
		else
		{
			ASSERT_EQ(scan, MODBUS_ASCII_SCAN_FRAME);
			ASSERT_EQ(len, flen);
		}
	}
}

TEST(AsciiScanDiscardsGarbageAndBadTerminators)
{
	const char garbage[] = "junk:010300000001FB\r\n";
	const char trailing_cr[] = ":0103\r";
	const char cr_not_lf[] = ":0103\rX";
	const char lone_lf[] = ":0103\n";
	u32 len = 0;

	ASSERT_EQ(modbus_ascii_scan((const u8*)garbage, sizeof(garbage) - 1, &len),
		  MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, 4);
	ASSERT_EQ(modbus_ascii_scan((const u8*)trailing_cr, sizeof(trailing_cr) - 1, &len),
		  MODBUS_ASCII_SCAN_NONE);
	ASSERT_EQ(modbus_ascii_scan((const u8*)cr_not_lf, sizeof(cr_not_lf) - 1, &len),
		  MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, sizeof(cr_not_lf) - 2); /* through CR, not the following byte */
	ASSERT_EQ(modbus_ascii_scan((const u8*)lone_lf, sizeof(lone_lf) - 1, &len),
		  MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, sizeof(lone_lf) - 1);
}

TEST(AsciiScanSkipsInterFrameWhitespace)
{
	const char gap_only[] = "\r\n \r\n";
	const char gap_frame[] = "\r\n :010300000001FB\r\n";
	const char junk_gap[] = "\r\njunk:010300000001FB\r\n";
	u32 len = 0;

	ASSERT_EQ(modbus_ascii_scan((const u8*)gap_only, sizeof(gap_only) - 1, &len),
		  MODBUS_ASCII_SCAN_SKIP);
	ASSERT_EQ(len, sizeof(gap_only) - 1);
	ASSERT_EQ(modbus_ascii_scan((const u8*)gap_frame, sizeof(gap_frame) - 1, &len),
		  MODBUS_ASCII_SCAN_SKIP);
	ASSERT_EQ(len, sizeof("\r\n ") - 1);
	ASSERT_EQ(modbus_ascii_scan((const u8*)junk_gap, sizeof(junk_gap) - 1, &len),
		  MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, sizeof("\r\njunk") - 1);
}

TEST(AsciiScanDiscardsOversizedFrameAndResyncs)
{
	u8 oversized[MODBUS_ASCII_MAX_FRAME + 4];
	u8 full[MODBUS_ASCII_MAX_FRAME];
	u32 len = 0;

	memset(oversized, '0', sizeof(oversized));
	oversized[0] = ':';
	oversized[sizeof(oversized) - 2] = '\r';
	oversized[sizeof(oversized) - 1] = '\n';
	ASSERT_EQ(modbus_ascii_scan(oversized, sizeof(oversized), &len), MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, sizeof(oversized));

	memset(full, '0', sizeof(full));
	full[0] = ':';
	full[sizeof(full) - 1] = ':';
	ASSERT_EQ(modbus_ascii_scan(full, sizeof(full), &len), MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, sizeof(full) - 1);
}

TEST(AsciiScanResyncsAtSecondColon)
{
	const char	stale[] = ":010300000001";
	const char	good[] = ":010300000001FB\r\n";
	u8		buf[MODBUS_ASCII_MAX_FRAME * 2];
	u32		stale_len = (u32)strlen(stale);
	u32		good_len = (u32)strlen(good);
	u32		len = 0;

	memcpy(buf, stale, stale_len);
	memcpy(buf + stale_len, good, good_len);
	ASSERT_EQ(modbus_ascii_scan(buf, stale_len + good_len, &len), MODBUS_ASCII_SCAN_DISCARD);
	ASSERT_EQ(len, stale_len);
	ASSERT_EQ(modbus_ascii_scan(buf + stale_len, good_len, &len), MODBUS_ASCII_SCAN_FRAME);
	ASSERT_EQ(len, good_len);
}

#ifndef _WIN32	/* the server tests below fork and use socketpair() */
typedef struct ascii_run_t ascii_run_t;
struct ascii_run_t
{
	device_t**	devices;
	u32		device_count;
};

static void
ascii_run(int fd, void* arg)
{
	ascii_run_t*		r = arg;
	proto_server_options_t	opts = { .fd = fd, .seed = 1, .devices = r->devices, .device_count = r->device_count };
	ascii_server_t		srv;

	(void)ascii_server_run(&srv, &opts);
}

static bool
ascii_child_start(ts_child_t* child, device_t** devices, u32 device_count)
{
	static ascii_run_t	run;

	run = (ascii_run_t){ .devices = devices, .device_count = device_count };
	return ts_child_start(child, ascii_run, &run);
}

TEST(AsciiServerPendingDelayedResponseHangupStopsWithoutSpin)
{
	/* Issue #51: POLLHUP with an undeliverable delayed response must stop the
	 * server, not spin through poll() until the delay expires. */
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = ts_make_holding_device(arena, 1, 0x3344);
	ts_child_t	child = { .pid = -1, .fd = -1 };
	DEFER(ts_defer_child_stop, &child);
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8		frame[MODBUS_ASCII_MAX_FRAME];
	u32		flen = 0;
	u64		cpu_before = 0;
	u64		cpu_after = 0;
	int		status = 0;
	bool		ok = false;

	ts_set_fault(dev, FAULT_DELAY, 500, 0, 100);
	{
		device_t* devices[] = { dev };
		ASSERT_EQ(ascii_child_start(&child, devices, 1));
	}

	flen = modbus_ascii_encode(frame, 1, req, sizeof(req));
	ok = flen > 0 && ts_send_fd(child.fd, frame, flen);
	usleep(120000); /* let the server queue the delayed response */
	if (ok) ok = ts_process_cpu_ms(child.pid, &cpu_before);
	if (ok)
	{
		close(child.fd);
		child.fd = -1;
	}
	/* The response is due 500 ms after the request; the server must be gone
	 * well before then and must not burn CPU on repeated POLLHUP. */
	if (ok) usleep(350000);
	if (ok && !ts_process_cpu_ms(child.pid, &cpu_after))
		cpu_after = cpu_before; /* process already exited; no spin */
	if (ok) ok = (cpu_after - cpu_before) < 200;
	if (ok)
	{
		pid_t done = waitpid(child.pid, &status, WNOHANG);

		ok = done == child.pid && WIFEXITED(status) && WEXITSTATUS(status) == 0;
		if (done == child.pid)
			child.pid = -1;
	}

	ASSERT_EQ(ts_child_stop(&child));
	ASSERT_EQ(ok);
}

TEST(AsciiServerEofAfterDelayedRequestSendsResponse)
{
	/* EOF without HUP must still drain the queued delayed response. */
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = ts_make_holding_device(arena, 1, 0x5678);
	ts_child_t	child = { .pid = -1, .fd = -1 };
	DEFER(ts_defer_child_stop, &child);
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8		frame[MODBUS_ASCII_MAX_FRAME];
	u8		pdu[MODBUS_MAX_PDU];
	u8		addr = 0;
	u32		flen = 0;
	u32		pdu_len = 0;
	u64		start = 0;
	bool		ok = false;

	ts_set_fault(dev, FAULT_DELAY, 200, 0, 100);
	{
		device_t* devices[] = { dev };
		ASSERT_EQ(ascii_child_start(&child, devices, 1));
	}

	flen = modbus_ascii_encode(frame, 1, req, sizeof(req));
	start = os_now_ms();
	ok = flen > 0 && ts_send_fd(child.fd, frame, flen);
	if (ok) ok = shutdown(child.fd, SHUT_WR) == 0;
	if (ok) ok = ts_ascii_recv_response(child.fd, &addr, pdu, &pdu_len, 1500, false);
	if (ok) ok = (os_now_ms() - start) >= 180;
	if (ok)
		ok = addr == 1 && pdu_len == 4 && pdu[0] == FC_READ_HOLDING_REGISTERS &&
		     get_be16(pdu + 2) == 0x5678;

	ASSERT_EQ(ts_child_stop(&child));
	ASSERT_EQ(ok);
}

static bool
recv_ascii_expect(int fd, u8 fc, u32 want_len, u16 value, u32 value_off)
{
	u8	pdu[MODBUS_MAX_PDU];
	u8	addr    = 0;
	u32	pdu_len = 0;

	return ts_ascii_recv_response(fd, &addr, pdu, &pdu_len, 1500, false) &&
	       addr == 1 &&
	       pdu_len == want_len &&
	       pdu[0] == fc &&
	       get_be16(pdu + value_off) == value;
}

TEST(AsciiServerRecoversFromOddInput)
{
	typedef enum { TRUNCATED, STALE_PARTIAL, SPLIT_CR_LF, WHITESPACE } odd_t;
	static const struct {
		const char*	name;
		odd_t		odd;
		bool		then_diag;	/* a clean frame follows: no error was counted */
	} cases[] = {
		{ "resync after a truncated frame", TRUNCATED, false },
		{ "stale partial frame times out", STALE_PARTIAL, false },
		/* Issue #58: CR in one read, LF in the next, no communication error */
		{ "frame split between CR and LF", SPLIT_CR_LF, true },
		{ "inter-frame whitespace is ignored", WHITESPACE, true },
	};
	const char	gap[] = "\r\n \r\n";
	u8		req[]  = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8		diag[] = { FC_DIAGNOSTICS, 0x00, 0x0C, 0x00, 0x00 };

	for (u32 i = 0; i < ARRAY_COUNT(cases); i++)
	{
		ts_line_t	line = { 0 };
		DEFER(ts_line_stop, &line);
		u8		frame[MODBUS_ASCII_MAX_FRAME];
		u8		both[MODBUS_ASCII_MAX_FRAME * 2];
		u32		flen;
		bool		ok;

		ASSERT_EQ(ts_line_start(&line, ELK_FRAMING_MODBUS_ASCII, (elk_modbus_endpoint_options_t){ 0 }, 1) &&
			  ts_line_holding(&line, 1, 1, 0x3344));
		flen = modbus_ascii_encode(frame, 1, req, sizeof(req));
		switch (cases[i].odd)
		{
		case TRUNCATED:
			/* drop LRC and CRLF of the first copy: no terminator */
			memcpy(both, frame, flen - 3);
			memcpy(both + flen - 3, frame, flen);
			ok = ts_send_fd(line.fd, both, 2 * flen - 3);
			break;
		case STALE_PARTIAL:
			ok = ts_send_fd(line.fd, frame, flen - 3);
			if (ok) { ts_settle(line.ctx); ts_clock_run(line.ctx, 1100000); }	/* beyond the 1 s inter-character timeout */
			if (ok) ok = ts_send_fd(line.fd, frame, flen);
			break;
		case SPLIT_CR_LF:
			ok = flen > 0 && ts_send_fd(line.fd, frame, flen - 1);
			if (ok) { ts_settle(line.ctx); ts_clock_run(line.ctx, 100000); }	/* the server has buffered the trailing CR */
			if (ok) ok = ts_send_fd(line.fd, frame + flen - 1, 1);
			break;
		case WHITESPACE:
			ok = ts_send_fd(line.fd, (const u8*)gap, sizeof(gap) - 1);
			if (ok) { ts_settle(line.ctx); ts_clock_run(line.ctx, 50000); }	/* a whitespace-only read is not a bad frame */
			if (ok) ok = ts_send_fd(line.fd, frame, flen);
			break;
		}
		ts_settle(line.ctx);
		if (ok)
			ok = recv_ascii_expect(line.fd, FC_READ_HOLDING_REGISTERS, 4, 0x3344, 2);
		if (ok && cases[i].then_diag)
		{
			flen = modbus_ascii_encode(frame, 1, diag, sizeof(diag));
			if (cases[i].odd == WHITESPACE)
				ok = ts_send_fd(line.fd, (const u8*)gap, sizeof(gap) - 1);
			if (ok) ok = ts_send_fd(line.fd, frame, flen);
			ts_settle(line.ctx);
			if (ok) ok = recv_ascii_expect(line.fd, FC_DIAGNOSTICS, 5, 0, 3);
		}
		if (!ok)
			fprintf(stderr, "ascii odd input '%s' failed\n", cases[i].name);
		ASSERT_EQ(ok);
	}
}

TEST(AsciiServerDelayedResponseKeepsQueuedRequest)
{
	ts_line_t	line = { 0 };
	DEFER(ts_line_stop, &line);
	elk_fault_t	slow = { .kind = ELK_FAULT_DELAY, .percent = 100, .delay_ms = 1200 };
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8		diag[] = { FC_DIAGNOSTICS, 0x00, 0x0C, 0x00, 0x00 };
	u8		frame[MODBUS_ASCII_MAX_FRAME];
	u8		addrs[2] = { 0 };
	u8		pdus[2][MODBUS_MAX_PDU] = { { 0 } };
	u32		lens[2] = { 0 };
	u32		flen = 0;
	bool		ok = false;

	ASSERT_EQ(ts_line_start(&line, ELK_FRAMING_MODBUS_ASCII, (elk_modbus_endpoint_options_t){ 0 }, 2) &&
		  ts_line_holding(&line, 1, 1, 0x3344) &&
		  ts_line_holding(&line, 2, 1, 0xABCD));
	ASSERT_EQ(elk_set_fault(line.ctx, TS_DEVICE("unit-1"), &slow), ELK_OK);

	flen = modbus_ascii_encode(frame, 1, req, sizeof(req));
	ok = flen > 0 && ts_send_fd(line.fd, frame, flen);
	ts_settle(line.ctx);
	ts_clock_run(line.ctx, 100000);	/* the first response is queued with a 1200 ms delay */
	flen = modbus_ascii_encode(frame, 2, req, sizeof(req));
	if (ok) ok = ts_send_fd(line.fd, frame, flen);
	ts_settle(line.ctx);
	ts_clock_run(line.ctx, 1000000);	/* across the idle timeout: nothing is sent yet */
	if (ok) ok = ts_no_data(line.fd, 0);
	ts_clock_run(line.ctx, 200000);
	ts_settle(line.ctx);

	if (ok) ok = ts_ascii_recv_frames(line.fd, 2, addrs, pdus, lens, 2000);
	if (ok)
		ok = addrs[0] == 1 && lens[0] == 4 && pdus[0][0] == FC_READ_HOLDING_REGISTERS &&
		     get_be16(pdus[0] + 2) == 0x3344 &&
		     addrs[1] == 2 && lens[1] == 4 && pdus[1][0] == FC_READ_HOLDING_REGISTERS &&
		     get_be16(pdus[1] + 2) == 0xABCD;

	/* The buffered request must not be counted as a bad ASCII frame. */
	if (ok)
	{
		flen = modbus_ascii_encode(frame, 2, diag, sizeof(diag));
		ok = flen > 0 && ts_send_fd(line.fd, frame, flen);
		ts_settle(line.ctx);
	}
	if (ok) ok = ts_ascii_recv_response(line.fd, &addrs[0], pdus[0], &lens[0], 1500, false);
	if (ok)
		ok = addrs[0] == 2 && lens[0] == 5 && pdus[0][0] == FC_DIAGNOSTICS &&
		     get_be16(pdus[0] + 3) == 0;

	ASSERT_EQ(ok);
}

#endif
