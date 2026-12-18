/**
 * @file
 * @brief Fuzzes the HTTP request path of the endpoint with the runtime control API enabled:
 *        head and Content-Length parsing, routing, the JSON body reader, and the device and
 *        fault operations, all without sockets.
 *
 * The first input byte picks the transport rules (TCP-like, MBAP) and the web page; the rest is
 * the request. The endpoint is bound to a wildcard so the Host check accepts IP literals.
 * Invariant: a built response is a well-formed HTTP response whose Content-Length matches
 * its body (HEAD aside), and its length stays inside the connection's output buffer.
 */
#include "fuzz_common.h"
#include "net/net_obs.h"
#include "proto/proto_control.h"
#include "proto/proto_obs.h"

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	static net_obs_t	obs;
	static bool		ready;
	static proto_control_t	control;
	static net_obs_modbus_t	modbus;
	static device_t*	devices[1];
	struct net_http_conn_t*	conn = &obs.http.conns[0];
	const char*		body;
	unsigned		length = 0;
	char			method[8] = "";

	if (size < 1)
		return 0;
	if (!ready)
	{
		devices[0] = fuzz_device();
		FUZZ_CHECK(net_obs_init(&obs, "tcp", NULL, 0) == 0);
		net_obs_modbus_attach(&obs, &modbus, devices, 1);
		control.obs         = &obs;
		control.modbus      = &modbus;
		obs.control.handler = proto_control_handle;
		obs.control.user    = &control;
		snprintf(obs.control.bind, sizeof(obs.control.bind), "0.0.0.0");
		snprintf(obs.control.allowed_hosts, sizeof(obs.control.allowed_hosts), "sim.test");
		ready = true;
	}
	control.tcp_like     = data[0] & 1;
	control.mbap         = (data[0] & 2) != 0;
	obs.control.ui       = (data[0] & 4) != 0;
	data++;
	size--;
	if (size > sizeof(conn->in) - 1)
		size = sizeof(conn->in) - 1;
	memset(conn, 0, offsetof(struct net_http_conn_t, in));
	conn->fd = -1;
	memcpy(conn->in, data, size);
	conn->in_len = (u32)size;
	conn->in[size] = '\0';
	/* The feed call may consume conn->in, so read the method first, as the server does. */
	sscanf(conn->in, "%7s", method);
	if (!net_obs_http_feed(&obs, conn) || !conn->writing)
		return 0;
	FUZZ_CHECK(conn->out_size <= sizeof(conn->out));
	FUZZ_CHECK(strncmp(conn->out, "HTTP/1.1 ", 9) == 0);
	body = memmem(conn->out, conn->out_size, "\r\n\r\n", 4);
	FUZZ_CHECK(body != NULL);
	body += 4;
	FUZZ_CHECK(sscanf(strstr(conn->out, "Content-Length: ") + 16, "%u", &length) == 1);
	if (strcmp(method, "HEAD") != 0)
		FUZZ_CHECK(length == (u32)(conn->out + conn->out_size - body) + conn->ext_len);
	return 0;
}
