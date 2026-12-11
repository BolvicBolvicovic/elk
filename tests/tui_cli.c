/* elk --tui: run the real binary, change a register over Modbus TCP and read the values it
 * prints to stdout, also with no endpoint. Each test uses its own port, so tests may run in
 * parallel. */
#include "vtest.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static ts_server_t g_show = {
	.pid		= -1,
	.master_fd	= -1,
	.probe_family	= AF_INET,
	.flags		= TS_CAPTURE_STDERR | TS_CAPTURE_STDOUT | TS_NULL_STDIN | TS_CLEAN_EXIT,
	.label		= "tui",
	.ready_needle	= "listening on"
};

static const char* const g_devices =
	"(device \"dev-7\" (id (modbus 7)) (point \"holding-10\" (id (modbus (holding 10))) readable writable (static 5)) (point \"holding-11\" (id (modbus (holding 11))) readable writable (type float32) (static 1.5)) (point \"holding-20\" (id (modbus (holding 20))) readable writable (type string) (length 2) (static \"Hi\")) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static 1)))\n";

SETUP_SUITE()
{
	(void)_ss_arena;
}

static const char*
elk_bin(void)
{
	const char* bin = getenv("ELK_BIN");

	return bin ? bin : "./elk";
}

static bool
show_write_config(void)
{
	char config[512];

	g_show.probe_port = ts_free_port();
	if (!g_show.probe_port)
		return false;
	snprintf(config, sizeof(config), "(endpoint \"ep\" (transport tcp) (port %u))\n%s", g_show.probe_port, g_devices);
	return ts_write_config(&g_show, "/tmp/elk-show-XXXXXX", config);
}

static bool
show_start(const char* flag, bool json)
{
	char*	argv[6];
	int	argc = 0;

	if (!show_write_config())
		return false;
	argv[argc++] = (char*)elk_bin();
	argv[argc++] = (char*)flag;
	if (json)
	{
		argv[argc++] = "--log-format";
		argv[argc++] = "json";
	}
	argv[argc++] = g_show.config;
	argv[argc]   = NULL;
	return ts_server_start(&g_show, argv);
}

/* Polls the captured stdout until it contains the text or 5 s pass. */
static bool
show_wait(const char* needle)
{
	u64 deadline = os_now_ms() + 5000;

	while (!ts_file_contains(g_show.stdout_path, needle))
	{
		if (os_now_ms() >= deadline)
			return false;
		usleep(10000);
	}
	return true;
}

/* Number of stdout lines that contain the text. */
static int
show_count(const char* needle)
{
	FILE*	file = fopen(g_show.stdout_path, "r");
	char	line[512];
	int	count = 0;

	if (!file)
		return -1;
	while (fgets(line, sizeof(line), file))
		count += strstr(line, needle) != NULL;
	fclose(file);
	return count;
}

static bool
show_write_holding(u16 address, u16 value)
{
	int	fd  = ts_connect_loopback(g_show.probe_port, AF_INET, 1000);
	u16	tid = ts_next_tid();
	u8	req[5] = { 0x06, (u8)(address >> 8), (u8)address, (u8)(value >> 8), (u8)value };
	u8	resp[MODBUS_MAX_PDU];
	u32	len = 0;
	bool	ok;

	if (fd < 0)
		return false;
	ok = ts_mbap_send(fd, 7, tid, req, sizeof(req)) &&
	     ts_mbap_recv(fd, 7, tid, resp, &len, 1000) &&
	     len == 5 &&
	     resp[0] == 0x06;
	close(fd);
	return ok;
}

TEST(TuiPrintsSnapshotThenOnlyChanges)
{
	DEFER(ts_defer_server_cleanup, &g_show);
	ASSERT_EQ(show_start("--tui=50", false));

	ASSERT_EQ(show_wait("unit 7 holding 10 = 5"));
	ASSERT_EQ(show_wait("unit 7 holding 11 = 1.5"));
	ASSERT_EQ(show_wait("unit 7 holding 20 = \"Hi\""));
	ASSERT_EQ(show_wait("unit 7 coil 0 = 1"));
	ASSERT_EQ(show_write_holding(10, 42));
	ASSERT_EQ(show_wait("unit 7 holding 10 = 42"));
	/* Let several more intervals pass: nothing unchanged may be printed again. */
	usleep(300000);
	ASSERT_EQ(show_count("holding 10 = 5"), 1);
	ASSERT_EQ(show_count("holding 10 = 42"), 1);
	ASSERT_EQ(show_count("holding 11 = 1.5"), 1);
	ASSERT_EQ(show_count("coil 0 = 1"), 1);
	ASSERT_EQ(ts_server_stop(&g_show));
}

TEST(TuiPrintsJsonLinesWithLogFormatJson)
{
	DEFER(ts_defer_server_cleanup, &g_show);
	ASSERT_EQ(show_start("-t", true));

	ASSERT_EQ(show_wait("{\"modbus_id\":7,\"space\":\"holding\",\"address\":10,\"value\":5}"));
	ASSERT_EQ(show_wait("{\"modbus_id\":7,\"space\":\"holding\",\"address\":20,\"value\":\"Hi\"}"));
	ASSERT_EQ(show_write_holding(10, 43));
	ASSERT_EQ(show_wait("{\"modbus_id\":7,\"space\":\"holding\",\"address\":10,\"value\":43}"));
	ASSERT_EQ(ts_server_stop(&g_show));
}

TEST(TuiRunsWithoutAnEndpoint)
{
	char*	argv[4];

	DEFER(ts_defer_server_cleanup, &g_show);
	ASSERT(ts_write_config(&g_show, "/tmp/elk-tui-XXXXXX", g_devices));
	snprintf(g_show.ready_needle, sizeof(g_show.ready_needle), "no endpoint to run");
	argv[0] = (char*)elk_bin();
	argv[1] = "-t";
	argv[2] = g_show.config;
	argv[3] = NULL;
	ASSERT(ts_server_start(&g_show, argv));
	/* The terminal UI belongs to the context: it shows the devices with no server running. */
	ASSERT(show_wait("unit 7 holding 10 = 5"));
	ASSERT(show_wait("unit 7 holding 20 = \"Hi\""));
	ASSERT(ts_server_stop(&g_show));
	snprintf(g_show.ready_needle, sizeof(g_show.ready_needle), "listening on");
}

static int
cli_status(const char* flag, const char* config)
{
	char*	argv[] = { (char*)elk_bin(), (char*)flag, (char*)config, NULL };
	char	out[512];

	return ts_exec(argv, NULL, out, sizeof(out));
}

TEST(TuiRejectsAnIntervalOutOfRange)
{
	DEFER(ts_defer_server_cleanup, &g_show);
	ASSERT_EQ(show_write_config());
	ASSERT_EQ(cli_status("--tui=9", g_show.config), 2);
	ASSERT_EQ(cli_status("--tui=60001", g_show.config), 2);
	ASSERT_EQ(cli_status("--tui=abc", g_show.config), 2);
	ASSERT_EQ(cli_status("--tui=", g_show.config), 2);
	ASSERT_EQ(ts_server_stop(&g_show));
}
