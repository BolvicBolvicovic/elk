/**
 * @file
 * @brief Node smoke test of the WebAssembly build (`make wasm-test`).
 *
 * Runs in one wasm instance, like the playground: a config loaded from text, servers on the
 * virtual network, and blocking client calls answered by those servers through the idle step of
 * src/wasm/runtime.c. Prints one line per check and exits nonzero on the first failure.
 */
#include "mogbus.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool	wasm_attach(mogbus_t* ctx);
void	wasm_detach(mogbus_t* ctx);
void	wasm_step(void);

static const char config[] =
	"(server (id \"tcp\") (mode tcp) (port 1502))\n"
	"(server (id \"udp\") (mode udp) (port 1503))\n"
	"(server (id \"rtu\") (mode rtu-tcp) (port 1504))\n"
	"(device (unit-id 1) (servers \"tcp\" \"udp\" \"rtu\") (holding 0 (static 42)) (holding 1 (static 0)))\n";

static mogbus_t*	g_ctx;
static mogbus_result_t	g_nested = MOGBUS_OK;

static void
check(bool ok, const char* what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
	{
		printf("     last error: %s\n", mogbus_last_error(g_ctx));
		exit(1);
	}
}

static mogbus_client_t*
open_client(mogbus_mode_t mode, uint16_t port, uint32_t timeout_ms)
{
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c = NULL;

	o.mode       = mode;
	o.host       = "127.0.0.1";
	o.port       = port;
	o.timeout_ms = timeout_ms;
	return mogbus_client_open(&o, &c) == MOGBUS_OK ? c : NULL;
}

/** A blocking call from inside a step cannot step again: it must time out, not recurse or hang. */
static void
on_written(void* user, mogbus_device_t* dev, const mogbus_access_t* access)
{
	mogbus_client_t*	c = open_client(MOGBUS_MODE_TCP, 1502, 50);
	uint16_t		v = 0;

	(void)user;
	(void)dev;
	(void)access;
	g_nested = c ? mogbus_client_read_holding_registers(c, 1, 0, 1, &v) : MOGBUS_ERR_IO;
	mogbus_client_close(c);
}

int
main(void)
{
	mogbus_client_t*	c;
	uint16_t		v[2] = { 0 };
	double			value = 0;

	mogbus_set_log_level(MOGBUS_LOG_WARN);
	check(mogbus_create(&g_ctx) == MOGBUS_OK, "create a context");
	check(mogbus_load_config_text(g_ctx, config) == MOGBUS_OK, "load config text");
	for (size_t i = 0; i < mogbus_config_server_count(g_ctx); i++)
		check(mogbus_server_create_from_config_at(g_ctx, i, &(mogbus_server_t*){ NULL }) == MOGBUS_OK,
		      "start a server from the config");
	check(wasm_attach(g_ctx), "attach the context to the runtime");

	c = open_client(MOGBUS_MODE_TCP, 1502, 1000);
	check(c && mogbus_client_read_holding_registers(c, 1, 0, 1, v) == MOGBUS_OK && v[0] == 42,
	      "tcp: blocking read answered by a server of the same instance");
	check(mogbus_client_write_register(c, 1, 1, 7) == MOGBUS_OK &&
	      mogbus_device_get_value(mogbus_find_device(g_ctx, 1), MOGBUS_HOLDING, 1, &value) == MOGBUS_OK &&
	      value == 7, "tcp: write reaches the device");
	mogbus_client_close(c);

	c = open_client(MOGBUS_MODE_UDP, 1503, 1000);
	check(c && mogbus_client_read_holding_registers(c, 1, 0, 2, v) == MOGBUS_OK && v[0] == 42 && v[1] == 7,
	      "udp: blocking read");
	mogbus_client_close(c);

	c = open_client(MOGBUS_MODE_RTU_TCP, 1504, 1000);
	check(c && mogbus_client_read_holding_registers(c, 1, 0, 1, v) == MOGBUS_OK && v[0] == 42,
	      "rtu-tcp: blocking read");
	mogbus_client_close(c);

	c = open_client(MOGBUS_MODE_TCP, 1599, 1000);
	check(c && mogbus_client_read_holding_registers(c, 1, 0, 1, v) != MOGBUS_OK,
	      "nothing listens: the request fails");
	mogbus_client_close(c);

	check(mogbus_device_set_written_hook(mogbus_find_device(g_ctx, 1), on_written, NULL) == MOGBUS_OK,
	      "install a written hook");
	c = open_client(MOGBUS_MODE_TCP, 1502, 1000);
	check(c && mogbus_client_write_register(c, 1, 1, 8) == MOGBUS_OK, "write that runs the hook");
	check(g_nested == MOGBUS_ERR_TIMEOUT, "a blocking call inside a step times out");
	mogbus_client_close(c);

	for (int i = 0; i < 3; i++)
		wasm_step();
	wasm_detach(g_ctx);
	mogbus_destroy(g_ctx);
	printf("wasm smoke test passed\n");
	return 0;
}
