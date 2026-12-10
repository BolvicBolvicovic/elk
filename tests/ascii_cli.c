#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/ascii.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_pty.h"
#include "tests/tests_utils/test_support.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#define ASCII_CLI_IO_TIMEOUT_MS		1500

static ts_server_t g_ascii_cli = {
	.pid		= -1,
	.master_fd	= -1,
	.flags		= TS_CAPTURE_STDERR | TS_NULL_STDIN | TS_NULL_STDOUT | TS_EXIT_IS_READY,
	.label		= "ascii cli",
	.ready_needle	= "ASCII listening on"
};

static bool
ascii_cli_verbose(void)
{
	return ts_verbose();
}

static void
ascii_cli_dump_stderr(void)
{
	ts_dump_stderr(&g_ascii_cli);
}

/* macOS resets a PTY's termios when its last slave descriptor closes, so the dirty line set up
 * before the server starts must be held open until the server is done with it. */
static int g_ascii_slave = -1;

static void
ascii_cli_stop(void)
{
	if (g_ascii_slave >= 0)
	{
		close(g_ascii_slave);
		g_ascii_slave = -1;
	}
	ASSERT_EQ(ts_server_stop(&g_ascii_cli));
}

static bool
ascii_cli_write_config(const char* text)
{
	return ts_write_config(&g_ascii_cli, "/tmp/elk-asciicli-XXXXXX", text);
}

static bool
ascii_cli_capture_stderr(void)
{
	return ts_temp_file(g_ascii_cli.stderr_path, sizeof(g_ascii_cli.stderr_path),
			    "/tmp/elk-asciiclierr-XXXXXX");
}

static bool
ascii_cli_file_contains(const char* path, const char* needle)
{
	return ts_file_contains(path, needle);
}

static bool
ascii_cli_wait_startup(pid_t pid)
{
	return ts_wait_startup(&g_ascii_cli, pid);
}

static bool
ascii_cli_start_with_args(char* const argv[])
{
	if (!ts_verbose() && !g_ascii_cli.stderr_path[0] && !ascii_cli_capture_stderr())
		return false;
	g_ascii_cli.flags |= TS_CAPTURE_STDERR;
	return ts_server_start(&g_ascii_cli, argv);
}

static bool
ascii_cli_start_device_with_options(const char* options, const char* devices, bool dirty_line)
{
	const char* bin = getenv("ELK_BIN");
	char config[1024];
	char* argv[3];
	int   slave = -1;
	char  name[128];
	struct termios tio;
	int n;

	if (!bin)
		bin = "./elk";
	if (openpty(&g_ascii_cli.master_fd, &slave, name, NULL, NULL) < 0)
		return false;
	if (tcgetattr(g_ascii_cli.master_fd, &tio) == 0)
	{
		cfmakeraw(&tio);
		cfsetispeed(&tio, B19200);
		cfsetospeed(&tio, B19200);
		if (dirty_line)
		{
			tio.c_cflag &= ~(CSIZE | PARENB | PARODD | CSTOPB | CRTSCTS);
#ifdef CMSPAR
			tio.c_cflag &= ~CMSPAR;
#endif
			tio.c_cflag |= CS7 | PARENB | PARODD | CSTOPB | CRTSCTS;
		}
		(void)tcsetattr(g_ascii_cli.master_fd, TCSANOW, &tio);
	}
#if defined(__linux__)
	close(slave);
#else
	g_ascii_slave = slave;
#endif
	n = snprintf(config, sizeof(config),
		     "(endpoint \"ep\" (transport ascii-device) (path \"%s\")%s%s)\n%s\n",
		     name, options[0] ? " " : "", options, devices);
	if (n <= 0 || (size_t)n >= sizeof(config))
		return false;
	if (!ascii_cli_write_config(config) || !ascii_cli_capture_stderr())
		return false;

	argv[0] = (char*)bin;
	argv[1] = g_ascii_cli.config;
	argv[2] = NULL;
	return ascii_cli_start_with_args(argv);
}

static bool
ascii_cli_start_device(const char* devices)
{
	return ascii_cli_start_device_with_options("", devices, false);
}

static bool
send_ascii_req_fd(int fd, u8 addr, const u8* pdu, u32 pdu_len)
{
	return ts_ascii_send(fd, addr, pdu, pdu_len, false);
}

static bool
recv_ascii_frames_fd(int fd, u32 expected, u8* addrs,
		     u8 (*pdus)[MODBUS_MAX_PDU], u32* lens, u32 timeout_ms)
{
	return ts_ascii_recv_frames(fd, expected, addrs, pdus, lens, timeout_ms);
}

static bool
ascii_cli_comm_error_count(u16* out)
{
	u8	req[] = { FC_DIAGNOSTICS, 0x00, 0x0C, 0x00, 0x00 };
	u8	addrs[1] = { 0 };
	u8	pdus[1][MODBUS_MAX_PDU] = { { 0 } };
	u32	lens[1] = { 0 };

	if (!send_ascii_req_fd(g_ascii_cli.master_fd, 1, req, sizeof(req)))
		return false;
	if (!recv_ascii_frames_fd(g_ascii_cli.master_fd, 1, addrs, pdus, lens,
				  ASCII_CLI_IO_TIMEOUT_MS))
		return false;
	if (addrs[0] != 1 || lens[0] != 5 || pdus[0][0] != FC_DIAGNOSTICS ||
	    pdus[0][1] != 0 || pdus[0][2] != 0x0C)
		return false;
	*out = get_be16(pdus[0] + 3);
	return true;
}

static bool
expect_silence_fd(int fd, u32 timeout_ms)
{
	return ts_no_data(fd, timeout_ms);
}

static bool
wait_for_process_exit(pid_t pid, int* status, u32 timeout_ms)
{
	return ts_wait_pid(pid, status, timeout_ms);
}

#define ASCII_CLI_RECV(n)	ASSERT_EQ(recv_ascii_frames_fd(g_ascii_cli.master_fd, (n), addrs, pdus, lens, \
							ASCII_CLI_IO_TIMEOUT_MS))

TEST(AsciiCliServesOverPtyDevice)
{
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 addrs[1] = { 0 };
	u8 pdus[1][MODBUS_MAX_PDU] = { { 0 } };
	u32 lens[1] = { 0 };

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n"));

	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, req, sizeof(req)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(lens[0], 4);
	ASSERT_EQ(pdus[0][0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(pdus[0][1], 2);
	ASSERT_EQ(get_be16(pdus[0] + 2), 0x1234);

	ascii_cli_stop();
}

TEST(AsciiCliLineFlagsAndServing)
{
	/* Linux PTYs force CS8 and strip PARENB, so tests/serial.c checks CS7 and
	 * PARENB directly; here verify the observable part of each selection and
	 * that the configured line still serves. */
	static const char* const options[] = { "", "(data-bits 7) (parity even) (stop-bits 1)" };

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	for (u32 c = 0; c < sizeof(options) / sizeof(options[0]); c++)
	{
		struct termios tio;
		u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
		u8 addrs[1] = { 0 };
		u8 pdus[1][MODBUS_MAX_PDU] = { { 0 } };
		u32 lens[1] = { 0 };

		ASSERT_EQ(ascii_cli_start_device_with_options(
			options[c], "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n", true));
		ASSERT_MSG(tcgetattr(g_ascii_cli.master_fd, &tio) == 0, "case \"%s\"", options[c]);
#if defined(__linux__)
		ASSERT_MSG((tio.c_cflag & CSIZE) == CS8, "case \"%s\": data bits", options[c]);
		ASSERT_MSG((tio.c_cflag & (PARENB | PARODD | CSTOPB | CRTSCTS)) == 0,
			   "case \"%s\": parity/stop/flow flags", options[c]);
#else
		/* A macOS PTY keeps what the server set. */
		ASSERT_MSG((tio.c_cflag & CSIZE) == (c == 0 ? CS8 : CS7), "case \"%s\": data bits", options[c]);
		ASSERT_MSG((tio.c_cflag & (PARENB | PARODD | CSTOPB | CRTSCTS)) == (c == 0 ? 0 : PARENB),
			   "case \"%s\": parity/stop/flow flags", options[c]);
#endif
#ifdef CMSPAR
		ASSERT_MSG((tio.c_cflag & CMSPAR) == 0, "case \"%s\": CMSPAR", options[c]);
#endif
		ASSERT_MSG((tio.c_cflag & (CLOCAL | CREAD)) == (CLOCAL | CREAD),
			   "case \"%s\": CLOCAL/CREAD", options[c]);
		ASSERT_MSG(cfgetispeed(&tio) == B19200 && cfgetospeed(&tio) == B19200,
			   "case \"%s\": speed in %lu out %lu", options[c], (unsigned long)cfgetispeed(&tio),
			   (unsigned long)cfgetospeed(&tio));
		ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, req, sizeof(req)));
		ASCII_CLI_RECV(1);
		ASSERT_MSG(addrs[0] == 1 && lens[0] == 4 && get_be16(pdus[0] + 2) == 0x1234,
			   "case \"%s\": reply", options[c]);

		ascii_cli_stop();
	}
}

TEST(AsciiCliChangeDelimiterRejectedAndCrlfFramingUnchanged)
{
	u8 delimiter_req[] = { FC_DIAGNOSTICS, 0x00, 0x03, 0x23, 0x00 };
	u8 register_req[]  = { FC_DIAGNOSTICS, 0x00, 0x02, 0x00, 0x00 };
	u8 read_req[]      = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 addrs[1] = { 0 };
	u8 pdus[1][MODBUS_MAX_PDU] = { { 0 } };
	u32 lens[1] = { 0 };

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n"));

	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, delimiter_req, sizeof(delimiter_req)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(lens[0], 2);
	ASSERT_EQ(pdus[0][0], FC_DIAGNOSTICS | 0x80);
	ASSERT_EQ(pdus[0][1], EXC_ILLEGAL_DATA_VALUE);

	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, register_req, sizeof(register_req)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(lens[0], 5);
	ASSERT_EQ(get_be16(pdus[0] + 3), 0);

	/* Framing is still CR LF: a normal request gets its normal answer. */
	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, read_req, sizeof(read_req)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(lens[0], 4);
	ASSERT_EQ(get_be16(pdus[0] + 2), 0x1234);

	ascii_cli_stop();
}

TEST(AsciiCliSilentOnBroadcastAndUnknownUnit)
{
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 addrs[1] = { 0 };
	u8 pdus[1][MODBUS_MAX_PDU] = { { 0 } };
	u32 lens[1] = { 0 };
	u8 both[MODBUS_ASCII_MAX_FRAME * 2];
	u32 both_len = 0;

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n"));

	both_len = modbus_ascii_encode(both, 0, req, sizeof(req));
	both_len += modbus_ascii_encode(both + both_len, 2, req, sizeof(req));
	ASSERT_EQ(ts_send_fd(g_ascii_cli.master_fd, both, both_len));
	ASSERT_EQ(expect_silence_fd(g_ascii_cli.master_fd, 200));
	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, req, sizeof(req)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(get_be16(pdus[0] + 2), 0x1234);

	ascii_cli_stop();
}

TEST(AsciiCliSilentOnBadLrc)
{
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	const char bad[] = ":010300000001FA\r\n";
	u8 addrs[1] = { 0 };
	u8 pdus[1][MODBUS_MAX_PDU] = { { 0 } };
	u32 lens[1] = { 0 };

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n"));

	ASSERT_EQ(ts_send_fd(g_ascii_cli.master_fd, (const u8*)bad, sizeof(bad) - 1));
	ASSERT_EQ(expect_silence_fd(g_ascii_cli.master_fd, 200));
	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, req, sizeof(req)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(get_be16(pdus[0] + 2), 0x1234);

	ascii_cli_stop();
}

TEST(AsciiCliCommErrorsIgnoreInterFrameWhitespace)
{
	const char	bad_lrc[] = ":010300000001FA\r\n";
	const char	gap[] = "\r\n \r\n";
	const char	bad_framing[] = ":0103\n";
	u8		bad_addr[] = { FC_READ_HOLDING_REGISTERS, 0x12, 0x34, 0x00, 0x01 };
	u8		addrs[1] = { 0 };
	u8		pdus[1][MODBUS_MAX_PDU] = { { 0 } };
	u32		lens[1] = { 0 };
	u16		count = 0;

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)))\n"));

	ASSERT_EQ(ts_send_fd(g_ascii_cli.master_fd, (const u8*)bad_lrc, sizeof(bad_lrc) - 1));
	ASSERT_EQ(expect_silence_fd(g_ascii_cli.master_fd, 100));
	ASSERT_EQ(ascii_cli_comm_error_count(&count));
	ASSERT_EQ(count, 1);

	/* A whitespace-only gap between frames is not a malformed frame. */
	ASSERT_EQ(ts_send_fd(g_ascii_cli.master_fd, (const u8*)gap, sizeof(gap) - 1));
	ASSERT_EQ(expect_silence_fd(g_ascii_cli.master_fd, 100));
	ASSERT_EQ(ascii_cli_comm_error_count(&count));
	ASSERT_EQ(count, 1);

	/* A frame discarded by the scanner (lone LF) still counts as one error. */
	ASSERT_EQ(ts_send_fd(g_ascii_cli.master_fd, (const u8*)bad_framing, sizeof(bad_framing) - 1));
	ASSERT_EQ(expect_silence_fd(g_ascii_cli.master_fd, 100));
	ASSERT_EQ(ascii_cli_comm_error_count(&count));
	ASSERT_EQ(count, 2);

	/* A decoded request returning an exception is not a communication error. */
	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, bad_addr, sizeof(bad_addr)));
	ASCII_CLI_RECV(1);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(lens[0], 2);
	ASSERT_EQ(pdus[0][0] & 0x80, 0x80);
	ASSERT_EQ(pdus[0][1], EXC_ILLEGAL_DATA_ADDRESS);
	ASSERT_EQ(ascii_cli_comm_error_count(&count));
	ASSERT_EQ(count, 2);

	ascii_cli_stop();
}

TEST(AsciiCliProcessesMultipleFramesInOneWrite)
{
	u8 req0[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8 req1[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	u8 addrs[2] = { 0 };
	u8 pdus[2][MODBUS_MAX_PDU] = { { 0 } };
	u32 lens[2] = { 0 };
	u8 both[MODBUS_ASCII_MAX_FRAME * 2];
	u32 both_len = 0;

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device(
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 4660)) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 1234)))\n"));

	both_len = modbus_ascii_encode(both, 1, req0, sizeof(req0));
	both_len += modbus_ascii_encode(both + both_len, 1, req1, sizeof(req1));
	ASSERT_EQ(ts_send_fd(g_ascii_cli.master_fd, both, both_len));
	ASCII_CLI_RECV(2);
	ASSERT_EQ(addrs[0], 1);
	ASSERT_EQ(lens[0], 4);
	ASSERT_EQ(get_be16(pdus[0] + 2), 0x1234);
	ASSERT_EQ(addrs[1], 1);
	ASSERT_EQ(lens[1], 4);
	ASSERT_EQ(get_be16(pdus[1] + 2), 0x04D2);

	ascii_cli_stop();
}

TEST(AsciiCliFaultDropSuppressesResponse)
{
	u8 req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	ASSERT_EQ(ascii_cli_start_device(
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 7)) (fault (kind drop) (percent 100)))\n"));

	ASSERT_EQ(send_ascii_req_fd(g_ascii_cli.master_fd, 1, req, sizeof(req)));
	ASSERT_EQ(expect_silence_fd(g_ascii_cli.master_fd, 250));

	ascii_cli_stop();
}

static void
ascii_cli_run_check(const char* config_text, char* const argv[],
		    int expected_status, const char* stderr_needle)
{
	int status = 0;

	ASSERT_EQ(ascii_cli_write_config(config_text));
	ASSERT_EQ(ascii_cli_capture_stderr());
	ASSERT_EQ(ascii_cli_start_with_args(argv));
	ASSERT_EQ(wait_for_process_exit(g_ascii_cli.pid, &status, 2000));
	g_ascii_cli.pid = -1;
	ASSERT_MSG(WIFEXITED(status) && WEXITSTATUS(status) == expected_status,
		   "status %d, expected %d", status, expected_status);
	if (stderr_needle)
		ASSERT_MSG(ascii_cli_file_contains(g_ascii_cli.stderr_path, stderr_needle),
			   "stderr lacks \"%s\"", stderr_needle);
	ascii_cli_stop();
}

TEST(AsciiCliConfigModeValidatesUnitIdsAndRejectsRemovedFlags)
{
	const char* bin = getenv("ELK_BIN");
	const char* ascii_valid = "(endpoint \"ep\" (transport ascii-pty))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n";
	const char* ascii_reserved = "(endpoint \"ep\" (transport ascii-pty))\n(device \"dev-248\" (id (modbus 248)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))\n";
	const char* ascii_7e1 = "(endpoint \"ep\" (transport ascii-device) (path \"/dev/ttyS0\") (data-bits 7) (parity even) (stop-bits 1))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n";
	const char* ascii_broadcast = "(endpoint \"ep\" (transport ascii-pty) (broadcast-execute on))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n";
	const char* valid = "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 1)))\n";

	DEFER(ts_defer_server_cleanup, &g_ascii_cli);
	if (!bin)
		bin = "./elk";

	{
		char* argv[] = { (char*)bin, "--check", g_ascii_cli.config, NULL };

		ascii_cli_run_check(ascii_reserved, argv, 1, "not valid for RTU/ASCII");
	}
	{
		char* argv[] = { (char*)bin, "--check", g_ascii_cli.config, NULL };

		ascii_cli_run_check(ascii_valid, argv, 0, NULL);
	}
	{
		char* argv[] = { (char*)bin, "--check", g_ascii_cli.config, NULL };

		ascii_cli_run_check(ascii_7e1, argv, 0, NULL);
	}
	{
		char* argv[] = { (char*)bin, "--check", g_ascii_cli.config, NULL };

		ascii_cli_run_check(ascii_broadcast, argv, 1, "ASCII never executes unit-0 broadcasts");
	}
	{
		char* argv[] = { (char*)bin, "--ascii-pty", "--port", "1502",
				 g_ascii_cli.config, NULL };

		ascii_cli_run_check(valid, argv, 2, "unknown option");
	}
}
