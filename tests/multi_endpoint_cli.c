/* A config with several servers: the real binary starts them all, runs them together and answers
 * on each. Every test picks its own free ports, so tests may run in parallel. */
#define _GNU_SOURCE
#include "vtest.h"
#include "modbus/bytes.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "tests/tests_utils/test_support.h"
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

static ts_server_t g_multi = {
	.pid		= -1,
	.master_fd	= -1,
	.flags		= TS_CAPTURE_STDERR | TS_NULL_STDIN | TS_NULL_STDOUT | TS_DEATH_SIGNAL | TS_CLEAN_EXIT,
	.label		= "multi endpoint",
	.ready_needle	= "listening on UDP"	/* the last server of the config */
};

static const u8 READ_HOLDING_0[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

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

/* Writes the three-server config (tcp, rtu-tcp, udp) and returns the ports through the arguments. */
static bool
write_config(u16* tcp_port, u16* rtu_port, u16* udp_port)
{
	char config[1024];

	*tcp_port = ts_free_port();
	*rtu_port = ts_free_port();
	*udp_port = ts_free_port();
	if (!*tcp_port || !*rtu_port || !*udp_port)
		return false;
	g_multi.probe_port = *tcp_port;
	snprintf(config, sizeof(config),
		 "(endpoint \"plant\" (transport tcp) (port %u))\n(endpoint \"gateway\" (transport rtu-tcp) (port %u))\n(endpoint \"legacy\" (transport udp) (port %u))\n(device \"meter\" (id (modbus 1)) (endpoints \"plant\" \"gateway\") (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 11)))\n(device \"sensor\" (id (modbus 2)) (endpoints \"legacy\") (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 22)))\n",
		 *tcp_port, *rtu_port, *udp_port);
	return ts_write_config(&g_multi, "/tmp/elk-multi-XXXXXX", config);
}

static bool
start(char* const extra[])
{
	char*	argv[6];
	int	argc = 0;

	argv[argc++] = (char*)elk_bin();
	for (int i = 0; extra && extra[i]; i++)
		argv[argc++] = extra[i];
	argv[argc++] = g_multi.config;
	argv[argc]   = NULL;
	return ts_server_start(&g_multi, argv);
}

TEST(MultiServerAnswersOnEveryTransport)
{
	u16	tcp_port, rtu_port, udp_port;
	u8	resp[MODBUS_MAX_PDU];
	u32	len = 0;
	int	tcp, rtu, udp;
	u8	addr = 0;
	u16	tid;

	DEFER(ts_defer_server_cleanup, &g_multi);
	ASSERT_EQ(write_config(&tcp_port, &rtu_port, &udp_port));
	ASSERT_EQ(start(NULL));

	tcp = ts_connect_loopback(tcp_port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &tcp);
	rtu = ts_connect_loopback(rtu_port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &rtu);
	udp = ts_udp_loopback(udp_port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &udp);
	ASSERT(tcp >= 0 && rtu >= 0 && udp >= 0);

	tid = ts_next_tid();
	ASSERT_EQ(ts_mbap_send(tcp, 1, tid, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(ts_mbap_recv(tcp, 1, tid, resp, &len, 1000));
	ASSERT_EQ(len == 4 && get_be16(resp + 2) == 11);

	ASSERT_EQ(ts_rtu_send(rtu, 1, READ_HOLDING_0, sizeof(READ_HOLDING_0), true));
	ASSERT_EQ(ts_rtu_recv(rtu, &addr, resp, &len, 1000, true));
	ASSERT_EQ(addr == 1 && len == 4 && get_be16(resp + 2) == 11);

	tid = ts_next_tid();
	ASSERT_EQ(ts_mbap_send(udp, 2, tid, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(ts_udp_mbap_recv(udp, 2, tid, resp, &len, 1000));
	ASSERT_EQ(len == 4 && get_be16(resp + 2) == 22);

	/* Unit 2 is only on the UDP server: the TCP server answers the gateway exception. */
	tid = ts_next_tid();
	ASSERT_EQ(ts_mbap_send(tcp, 2, tid, READ_HOLDING_0, sizeof(READ_HOLDING_0)));
	ASSERT_EQ(ts_mbap_recv(tcp, 2, tid, resp, &len, 1000));
	ASSERT_EQ(len == 2 && resp[0] == (FC_READ_HOLDING_REGISTERS | 0x80) &&
		  resp[1] == EXC_GATEWAY_TARGET_FAILED);

	/* Every server logs with its id as a prefix. */
	ASSERT_EQ(ts_file_contains(g_multi.stderr_path, "[plant] listening on") &&
		  ts_file_contains(g_multi.stderr_path, "[gateway] RTU-over-TCP listening on") &&
		  ts_file_contains(g_multi.stderr_path, "[legacy] listening on UDP"));

	ASSERT_EQ(ts_server_stop(&g_multi));
}

/* Runs the binary with the arguments and the config; returns its exit status and output. */
static int
run_elk(const char* flags, char* out, size_t cap)
{
	char	cmd[512];
	char*	argv[8];

	snprintf(cmd, sizeof(cmd), "%s %s %s", elk_bin(), flags, g_multi.config);
	ts_split_args(cmd, argv, 8);
	return ts_exec(argv, NULL, out, cap);
}

TEST(MultiServerCheckShowsEachServerAndItsDevices)
{
	u16	tcp_port, rtu_port, udp_port;
	char	out[4096];

	DEFER(ts_defer_server_cleanup, &g_multi);
	ASSERT_EQ(write_config(&tcp_port, &rtu_port, &udp_port));
	ASSERT_EQ(run_elk("--check=verbose", out, sizeof(out)), 0);
	ASSERT_EQ(strstr(out, "[plant] 1 device on 127.0.0.1:") != NULL);
	ASSERT_EQ(strstr(out, "[gateway] 1 device, RTU-over-TCP") != NULL);
	ASSERT_EQ(strstr(out, "[legacy] 1 device, UDP") != NULL);
	ASSERT_EQ(strstr(out, "unit 1   meter") != NULL && strstr(out, "unit 2   sensor") != NULL);
	ASSERT_EQ(strstr(out, "config OK") != NULL);
}

TEST(NoEndpointConfigKeepsSimulatingUntilStopped)
{
	ts_server_t	s;
	char*		argv[3];

	ts_server_init(&s, "no endpoint");
	DEFER(ts_defer_server_cleanup, &s);
	s.flags |= TS_NULL_STDIN | TS_NULL_STDOUT;
	snprintf(s.ready_needle, sizeof(s.ready_needle), "no endpoint to run");
	ASSERT(ts_write_config(&s, "/tmp/elk-noep-XXXXXX",
		"(device \"motor\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))"));
	argv[0] = (char*)elk_bin();
	argv[1] = s.config;
	argv[2] = NULL;
	ASSERT(ts_server_start(&s, argv));
	/* The run stays in its frame loop (the test stops it) instead of returning at once. */
	ASSERT(ts_file_contains(s.stderr_path, "[warn]") &&
	       ts_file_contains(s.stderr_path, "no endpoint to run") &&
	       ts_file_contains(s.stderr_path, "only simulated"));
	ASSERT(ts_server_stop(&s));	/* SIGTERM: a clean stop, exit 0 */
}

TEST(NoEndpointCheckShowsTheRemotes)
{
	char	out[4096];

	ts_server_init(&g_multi, "no endpoint check");
	DEFER(ts_defer_server_cleanup, &g_multi);
	ASSERT(ts_write_config(&g_multi, "/tmp/elk-noep-XXXXXX",
		"(remote \"broker\" (transport mqtt) (address \"127.0.0.1\") (port 1883))\n"
		"(device \"motor\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable))"));
	ASSERT_EQ(run_elk("--check=verbose", out, sizeof(out)), 0);
	ASSERT(strstr(out, "1 device, no endpoint") != NULL);
	ASSERT(strstr(out, "remote broker: ") != NULL);
	ASSERT(strstr(out, "only simulates") == NULL);
}

/* --web and --endpoint apply to an endpoint of the config: with none they are an error, not
 * silently ignored (neither a run nor --check starts anything for them). */
TEST(NoEndpointConfigRejectsWebAndEndpointOptions)
{
	char	out[4096];

	ts_server_init(&g_multi, "no endpoint web");
	DEFER(ts_defer_server_cleanup, &g_multi);
	ASSERT(ts_write_config(&g_multi, "/tmp/elk-noep-XXXXXX",
		"(device \"motor\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable))"));
	ASSERT_EQ(run_elk("--web", out, sizeof(out)), 2);
	ASSERT(strstr(out, "--web needs an (endpoint ...)") != NULL);
	ASSERT_EQ(run_elk("--check --web", out, sizeof(out)), 2);
	ASSERT_EQ(run_elk("--endpoint nosuch", out, sizeof(out)), 2);
	ASSERT(strstr(out, "no endpoint with id 'nosuch'") != NULL);
	ASSERT_EQ(run_elk("--check --endpoint nosuch", out, sizeof(out)), 2);
	ASSERT_EQ(run_elk("--check=verbose", out, sizeof(out)), 0);
}

TEST(MultiServerHealthProbesTheFirstOrTheSelectedServer)
{
	u16	tcp_port, rtu_port, udp_port;
	char	out[4096];

	DEFER(ts_defer_server_cleanup, &g_multi);
	ASSERT_EQ(write_config(&tcp_port, &rtu_port, &udp_port));
	ASSERT_EQ(start(NULL));
	ASSERT_EQ(run_elk("--health", out, sizeof(out)), 0);
	ASSERT_EQ(run_elk("--health --endpoint legacy", out, sizeof(out)), 0);
	ASSERT_EQ(run_elk("--health --endpoint gateway", out, sizeof(out)), 0);
	ASSERT_EQ(run_elk("--health --endpoint nope", out, sizeof(out)), 2);
	ASSERT_EQ(strstr(out, "no endpoint with id 'nope'") != NULL);
	ASSERT_EQ(ts_server_stop(&g_multi));

	/* The stop removed the config; write it again on fresh ports where nothing listens: unhealthy. */
	ASSERT_EQ(write_config(&tcp_port, &rtu_port, &udp_port));
	ASSERT_EQ(run_elk("--health --timeout-ms 200 --endpoint legacy", out, sizeof(out)), 1);
}

TEST(ServerAppliesTheEndpointFaultsOfEachSection)
{
	char	config[512];
	char	out[4096];
	u16	tcp_port = ts_free_port();
	u16	udp_port = ts_free_port();

	DEFER(ts_defer_server_cleanup, &g_multi);
	ASSERT(tcp_port && udp_port);
	g_multi.probe_port = tcp_port;
	snprintf(config, sizeof(config),
		 "(endpoint \"clean\" (transport tcp) (port %u))\n(endpoint \"lossy\" (transport udp) (port %u) (fault (kind drop)))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"clean\" \"lossy\") (point \"holding-0\" (id (modbus (holding 0))) readable writable))\n",
		 tcp_port, udp_port);
	ASSERT(ts_write_config(&g_multi, "/tmp/elk-multi-XXXXXX", config));
	ASSERT(start(NULL));
	ASSERT_EQ(run_elk("--health --endpoint clean", out, sizeof(out)), 0);
	ASSERT_EQ(run_elk("--health --timeout-ms 200 --endpoint lossy", out, sizeof(out)), 1);
	ASSERT(ts_server_stop(&g_multi));
}

TEST(MultiServerRefusesClashingPorts)
{
	char	config[512];
	char	out[4096];
	u16	port = ts_free_port();

	DEFER(ts_defer_server_cleanup, &g_multi);
	g_multi.probe_port = port;
	snprintf(config, sizeof(config),
		 "(endpoint \"a\" (transport tcp) (port %u))\n(endpoint \"b\" (transport rtu-tcp) (port %u))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\") (point \"holding-0\" (id (modbus (holding 0))) readable writable))\n", port, port);
	ASSERT_EQ(ts_write_config(&g_multi, "/tmp/elk-multi-XXXXXX", config));
	ASSERT_EQ(run_elk("--check", out, sizeof(out)), 1);
	ASSERT_EQ(strstr(out, "both listen on TCP port") != NULL);
}
