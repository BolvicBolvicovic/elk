/**
 * @file
 * @brief Node smoke test of the WebAssembly build (`make wasm-test`).
 *
 * Runs in one wasm instance, like the playground: a config loaded from text, endpoints on the
 * virtual network, and blocking client calls answered by those endpoints through the idle step of
 * src/wasm/runtime.c. Prints one line per check and exits nonzero on the first failure.
 */
#include "elk.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool	wasm_attach(elk_t* ctx);
void	wasm_detach(elk_t* ctx);
void	wasm_step(void);
int	wasm_http(unsigned port, const char* request, unsigned len, char* out, unsigned cap);

static const char config[] =
	"(endpoint \"tcp\" (port 1502) (http (port 9102) (control on)))\n"
	"(endpoint \"udp\" (link udp) (port 1503))\n"
	"(endpoint \"rtu\" (modbus rtu) (port 1504))\n"
	"(device \"dev-1\" (id (modbus 1)) (endpoints \"tcp\" \"udp\" \"rtu\")\n"
	"  (point \"holding-0\" (id (modbus (holding 0))) (static 42))\n"
	"  (point \"holding-1\" (id (modbus (holding 1))) (static 0)))\n";

static elk_t*	g_ctx;
/* The name of the first device of the context. */
static const char*
first_device(void)
{
	static const char*	names[ELK_MAX_DEVICES];
	elk_list_t		list = { .names = names, .capacity = ELK_MAX_DEVICES };

	return elk_list(g_ctx, ELK_OBJECT_DEVICE, NULL, &list) == ELK_OK && list.count ? names[0] : NULL;
}

static elk_result_t	g_nested = ELK_OK;

static void
check(bool ok, const char* what)
{
	printf("%s %s\n", ok ? "ok  " : "FAIL", what);
	if (!ok)
	{
		printf("     last error: %s\n", elk_last_error(g_ctx));
		exit(1);
	}
}

static elk_client_t*
open_client(elk_link_t link, elk_framing_t framing, uint16_t port, uint32_t timeout_ms)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*	c = NULL;

	o.link.kind           = link;
	o.framing             = framing;
	o.link.tcp.address    = "127.0.0.1";	/* the tcp and udp members start alike */
	o.link.tcp.port       = port;
	o.timeout_ms = timeout_ms;
	return elk_client_open(&o, &c) == ELK_OK ? c : NULL;
}

/** Reads count (at most 2) holding registers of unit 1 as raw values. */
static elk_result_t
read_holding(elk_client_t* c, uint16_t address, uint32_t count, uint16_t* out)
{
	elk_target_t	target = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, address), .type = ELK_TYPE_U16, .count = count };
	elk_value_t	values[2];
	target.device = ELK_MODBUS_UNIT(1);
	elk_result_t	result = elk_client_read(c, &target, values);

	for (uint32_t i = 0; result == ELK_OK && i < count; i++)
		out[i] = values[i].value.as_u16;
	return result;
}

/** Writes one holding register of unit 1. */
static elk_result_t
write_holding(elk_client_t* c, uint16_t address, uint16_t value)
{
	elk_target_t	target = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, address), .type = ELK_TYPE_U16 };
	elk_value_t	v = ELK_U16(value);

	target.device = ELK_MODBUS_UNIT(1);
	return elk_client_write(c, &target, &v);
}

/** A blocking call from inside a step cannot step again: it must time out, not recurse or hang. */
static uint8_t
on_written(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)point;
	elk_client_t*	c = open_client(ELK_LINK_TCP, ELK_FRAMING_MODBUS_MBAP, 1502, 50);
	uint16_t		v = 0;

	(void)user;
	(void)ctx;
	(void)device;
	(void)access;
	g_nested = c ? read_holding(c, 0, 1, &v) : ELK_ERR_IO;
	elk_client_close(c);
	return 0;
}

int
main(void)
{
	elk_client_t*	c;
	uint16_t		v[2] = { 0 };
	elk_value_t		value = { 0 };
	elk_options_t		loaded;
	elk_t*			loader = NULL;

	elk_set_log_level(ELK_LOG_WARN);
	check(elk_create(&loader) == ELK_OK, "create a context to read the config in");
	check(elk_load_config(loader, ELK_CONFIG_TEXT, config, &loaded) == ELK_OK, "load config text");
	check(elk_build(&loaded, &g_ctx) == ELK_OK, "build the context, with the servers of the config");
	elk_destroy(loader);
	check(wasm_attach(g_ctx), "attach the context to the runtime");

	c = open_client(ELK_LINK_TCP, ELK_FRAMING_MODBUS_MBAP, 1502, 1000);
	check(c && read_holding(c, 0, 1, v) == ELK_OK && v[0] == 42,
	      "tcp: blocking read answered by a server of the same instance");
	check(write_holding(c, 1, 7) == ELK_OK &&
	      elk_device_read(g_ctx, first_device(), "holding-1", &value) == ELK_OK &&
	      value.type == ELK_TYPE_U16 && value.value.as_u16 == 7, "tcp: write reaches the device");
	elk_client_close(c);

	c = open_client(ELK_LINK_UDP, ELK_FRAMING_MODBUS_MBAP, 1503, 1000);
	check(c && read_holding(c, 0, 2, v) == ELK_OK && v[0] == 42 && v[1] == 7,
	      "udp: blocking read");
	elk_client_close(c);

	c = open_client(ELK_LINK_TCP, ELK_FRAMING_MODBUS_RTU, 1504, 1000);
	check(c && read_holding(c, 0, 1, v) == ELK_OK && v[0] == 42,
	      "rtu-tcp: blocking read");
	elk_client_close(c);

	c = open_client(ELK_LINK_TCP, ELK_FRAMING_MODBUS_MBAP, 1599, 1000);
	check(c && read_holding(c, 0, 1, v) != ELK_OK,
	      "nothing listens: the request fails");
	elk_client_close(c);

	check(elk_set_hook(g_ctx, &(elk_hook_t){ .device = first_device(), .point = "holding-1",
				       .phase = ELK_HOOK_AFTER_WRITE, .fn = on_written }) == ELK_OK,
	      "install a point on-write callback");
	c = open_client(ELK_LINK_TCP, ELK_FRAMING_MODBUS_MBAP, 1502, 1000);
	check(c && write_holding(c, 1, 8) == ELK_OK, "write that runs the callback");
	check(g_nested == ELK_ERR_TIMEOUT, "a blocking call inside a step times out");
	elk_client_close(c);

	{
		static const char	get[] = "GET /api/devices HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
		static char		reply[4096];
		int			n = wasm_http(9102, get, sizeof get - 1, reply, sizeof reply);

		check(n > 0 && strstr(reply, "HTTP/1.1 200 OK") && strstr(reply, "\"unit\":1"),
		      "http: GET /api/devices answered by the control API of the same instance");
		check(wasm_http(9102, get, sizeof get - 1, reply, 16) == -2, "http: a reply larger than the buffer is reported");
		check(wasm_http(9199, get, sizeof get - 1, reply, sizeof reply) == -1, "http: nothing listens, the call fails");
	}
	for (int i = 0; i < 3; i++)
		wasm_step();
	wasm_detach(g_ctx);
	elk_destroy(g_ctx);
	printf("wasm smoke test passed\n");
	return 0;
}
