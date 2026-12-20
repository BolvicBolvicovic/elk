/* Observability: request metrics, Prometheus rendering and the HTTP endpoint, driven in-process. */
#define _GNU_SOURCE
#include "vtest.h"
#include "elk.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "proto/proto_control.h"
#include "proto/proto_obs.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "vlib/arena.h"
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tests/tests_utils/test_support.h"
#ifndef _WIN32
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

TS_CONTEXT_PER_TEST(ts_ctx)

static net_obs_modbus_t g_modbus;	/* the protocol section of the test's obs, as the endpoint owns it */

static s32
obs_init(net_obs_t* obs, const char* transport, device_t** devs, u32 count, const char* bind, u16 port)
{
	s32 rc = net_obs_init(obs, transport, bind, port);

	net_obs_modbus_attach(obs, &g_modbus, devs, count);
	return rc;
}

/* Installs the handler the way the endpoint does; one control state per test (statics, like the obs). */
static proto_control_t g_control;

static void
enable_control(net_obs_t* obs, bool tcp_like, bool mbap)
{
	g_control = (proto_control_t){ .obs = obs, .modbus = &g_modbus, .tcp_like = tcp_like, .mbap = mbap };
	obs->control.handler = proto_control_handle;
	obs->control.user    = &g_control;
}

/* DEFER callback; net_obs_t holds the connection buffers (over 100 KB), so the tests keep it static, off the stack. */
static void
obs_close(void* obs)
{
	net_obs_close(obs);
}

static device_t*
make_device(arena_t* arena, u8 unit, const char* name)
{
	device_t*	dev = device_new(arena, 0);
	point_t		p   = { .kind = POINT_STATIC, .space = SPACE_HOLDING, .type = VT_U16 };

	dev->unit_id = unit;
	snprintf(dev->name, sizeof(dev->name), "%s", name);
	device_add_point(dev, &p);
	return dev;
}

static const u8 OK_RESP[]  = { FC_READ_HOLDING_REGISTERS, 0x02, 0x00, 0x2A };
static const u8 EXC_RESP[] = { FC_READ_HOLDING_REGISTERS | 0x80, EXC_ILLEGAL_DATA_ADDRESS };

TEST(ObsCountsRequestsByOutcomeDeviceAndFault)
{
	arena_t*		arena = ARENA_ALLOC();
	device_t*		devs[] = { make_device(arena, 1, "a"), make_device(arena, 2, "b") };
	net_obs_t		obs;
	fault_decision_t	delayed = { .delay_ms = 30 };
	fault_decision_t	dropped = { .drop = true };

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(obs_init(&obs, "tcp", devs, 2, NULL, 0), 0);
	net_obs_request(&obs, "peer", devs[0], 1, 3, OK_RESP, sizeof(OK_RESP), &delayed);
	net_obs_request(&obs, "peer", devs[1], 2, 3, EXC_RESP, sizeof(EXC_RESP), NULL);
	net_obs_request(&obs, "peer", devs[1], 2, 6, OK_RESP, sizeof(OK_RESP), &dropped);
	net_obs_request(&obs, NULL, NULL, 0, 6, NULL, 0, NULL);		/* broadcast */
	net_obs_rejected(&obs);
	net_obs_connection(&obs, true);
	net_obs_connection(&obs, true);
	net_obs_connection(&obs, false);

	ASSERT_EQ(g_modbus.requests_by_fc[3] == 2 && g_modbus.requests_by_fc[6] == 2);
	ASSERT_EQ(g_modbus.responses[NET_RESULT_OK] == 1 &&
		  g_modbus.responses[NET_RESULT_EXCEPTION] == 1 &&
		  g_modbus.responses[NET_RESULT_DROPPED] == 1 &&
		  g_modbus.responses[NET_RESULT_NONE] == 1);
	ASSERT_EQ(g_modbus.device[0].requests == 1 && g_modbus.device[1].requests == 2);
	ASSERT_EQ(g_modbus.device[1].exceptions[EXC_ILLEGAL_DATA_ADDRESS], 1);
	ASSERT_EQ(g_modbus.device[0].faults[FAULT_DELAY] == 1 && g_modbus.device[1].faults[FAULT_DROP] == 1);
	/* Only answered requests have a latency: 30 ms lands in the 50 ms bucket, 0 ms in the first. */
	ASSERT_EQ(obs.metrics.latency_count == 2 && obs.metrics.latency_sum_ms == 30);
	ASSERT_EQ(obs.metrics.latency_bucket[0] == 1 && obs.metrics.latency_bucket[4] == 1);
	ASSERT_EQ(obs.metrics.frames_rejected, 1);
	ASSERT_EQ(obs.metrics.connections_total == 2 && obs.metrics.connections_active == 1);
	net_obs_close(&obs);
}

TEST(ObsRendersPrometheusText)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 7, "Meter \"A\"\\1") };
	net_obs_t	obs;
	char		out[NET_OBS_HTTP_OUT];
	char		tiny[64];
	u32		len;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(obs_init(&obs, "rtu-udp", devs, 1, NULL, 0), 0);
	obs.link_name    = "udp";
	obs.framing_name = "rtu";
	obs.ready = true;
	net_obs_request(&obs, NULL, devs[0], 7, 3, EXC_RESP, sizeof(EXC_RESP), NULL);
	len = net_obs_render_metrics(&obs, out, sizeof(out));
	ASSERT_EQ(len > 0 && len == strlen(out));
	ASSERT_EQ(strstr(out, "elk_info{version=\"") != NULL && strstr(out, "link=\"udp\",framing=\"rtu\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nelk_ready 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nelk_requests_total{fc=\"3\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nelk_responses_total{result=\"exception\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nelk_device_exceptions_total{unit=\"7\",code=\"2\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "elk_device_info{unit=\"7\",name=\"Meter \\\"A\\\"\\\\1\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "elk_response_latency_seconds_bucket{le=\"+Inf\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "# TYPE elk_response_latency_seconds histogram\n") != NULL);
	ASSERT_EQ(net_obs_render_metrics(&obs, tiny, sizeof(tiny)), 0);
	net_obs_close(&obs);
}

#ifndef _WIN32	/* the HTTP and control tests below drive real loopback sockets with POSIX calls */
/* True when the peer closed the connection: EOF, or a reset because the endpoint closed with
 * unread input (an oversized request). */
static bool
closed_by_peer(int fd, u32 timeout_ms)
{
	struct pollfd	pfd = { .fd = fd, .events = POLLIN };
	char		c;

	return poll(&pfd, 1, (int)timeout_ms) > 0 && recv(fd, &c, 1, 0) <= 0;
}

/* Sends one HTTP request and steps net_poll() until the response is complete. */
static bool
http_get(net_obs_t* obs, u16 port, const char* request, char* out, u32 cap)
{
	int	fd = ts_connect_loopback(port, AF_INET, 1000);
	u32	len = 0;
	u64	deadline = os_now_ms() + 2000;

	if (fd < 0)
		return false;
	if (send(fd, request, strlen(request), MSG_NOSIGNAL) != (ssize_t)strlen(request))
	{
		close(fd);
		return false;
	}
	while (os_now_ms() < deadline && len + 1 < cap)
	{
		struct pollfd	pfd = { .fd = fd, .events = POLLIN };
		ssize_t		got;

		(void)net_poll(obs, NULL, 0, 5);
		if (poll(&pfd, 1, 0) <= 0)
			continue;
		got = recv(fd, out + len, cap - 1 - len, 0);
		if (got <= 0)
			break;
		len += (u32)got;
	}
	out[len] = '\0';
	close(fd);
	return len > 0;
}

TEST(ObsHttpServesHealthReadinessAndMetrics)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 1, "a") };
	static net_obs_t obs;
	u16		port = ts_free_port();
	static char	resp[NET_OBS_HTTP_OUT + 512];

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	ASSERT_EQ(http_get(&obs, port, "GET /healthz HTTP/1.1\r\nHost: x\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 200 OK\r\n", 17) == 0 && strstr(resp, "\r\n\r\nok\n") != NULL);
	ASSERT_EQ(http_get(&obs, port, "GET /readyz HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 503 ", 13) == 0);	/* not ready until the transport runs */
	obs.ready = true;
	ASSERT_EQ(http_get(&obs, port, "GET /readyz?verbose HTTP/1.0\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 200 OK\r\n", 17) == 0);
	ASSERT_EQ(http_get(&obs, port, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "Content-Type: text/plain; version=0.0.4") != NULL &&
		  strstr(resp, "\nelk_ready 1\n") != NULL);
	ASSERT_EQ(http_get(&obs, port, "HEAD /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "Content-Length: ") != NULL && strstr(resp, "elk_ready") == NULL);
	/* A restart fault holds the listener closed: not ready until it reopens. */
	obs.link.restart.down = true;
	ASSERT_EQ(http_get(&obs, port, "GET /readyz HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 503 ", 13) == 0);
	ASSERT_EQ(http_get(&obs, port, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "\nelk_ready 0\n") != NULL);
	obs.link.restart.down = false;
	ASSERT_EQ(http_get(&obs, port, "GET /other HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 404 ", 13) == 0);
	ASSERT_EQ(http_get(&obs, port, "POST /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 405 ", 13) == 0);
}

static void
close_stalled(void* fds)
{
	for (u32 i = 0; i < NET_OBS_HTTP_CONNS; i++)
		ts_defer_close_fd(&((int*)fds)[i]);
}

TEST(ObsHttpClosesStalledAndOversizedClients)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 1, "a") };
	static net_obs_t obs;
	u16		port = ts_free_port();
	char		big[NET_OBS_HTTP_IN + 16];
	char		resp[256];
	int		stalled[NET_OBS_HTTP_CONNS];
	int		fd;
	u64		deadline;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	for (u32 i = 0; i < NET_OBS_HTTP_CONNS; i++)
		stalled[i] = -1;
	DEFER(close_stalled, stalled);
	/* Fill every slot with a client that never sends; they must not block a later probe for
	 * longer than the connection timeout. */
	for (u32 i = 0; i < NET_OBS_HTTP_CONNS; i++)
	{
		stalled[i] = ts_connect_loopback(port, AF_INET, 1000);
		ASSERT_EQ(stalled[i] >= 0);
	}
	deadline = os_now_ms() + NET_OBS_HTTP_TIMEOUT_MS + 500;
	while (os_now_ms() < deadline)
		(void)net_poll(&obs, NULL, 0, 20);
	for (u32 i = 0; i < NET_OBS_HTTP_CONNS; i++)
	{
		ASSERT_EQ(ts_wait_eof(stalled[i], 500));
	}
	ASSERT_EQ(http_get(&obs, port, "GET /healthz HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strncmp(resp, "HTTP/1.1 200 OK\r\n", 17) == 0);

	/* A request head larger than the buffer is closed without a response. */
	memset(big, 'a', sizeof(big));
	memcpy(big, "GET /", 5);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0 && send(fd, big, sizeof(big), MSG_NOSIGNAL) == (ssize_t)sizeof(big));
	deadline = os_now_ms() + 1000;
	while (os_now_ms() < deadline)
		(void)net_poll(&obs, NULL, 0, 5);
	ASSERT_EQ(closed_by_peer(fd, 500));
}

TEST(ObsInitFailsWhenThePortIsTaken)
{
	static net_obs_t a;
	static net_obs_t b;
	u16		port = ts_free_port();

	ASSERT_EQ(net_obs_init(&a, "tcp", "127.0.0.1", port), 0);
	DEFER(obs_close, &a);
	ASSERT_EQ(net_obs_init(&b, "tcp", "127.0.0.1", port), -1);
	net_obs_close(&b);
}

/* ---- Runtime control API ---- */


static device_t*
make_control_device(arena_t* arena)
{
	device_t*	dev = device_new(arena, 0);
	point_t		p   = { .kind = POINT_STATIC, .space = SPACE_HOLDING, .type = VT_U16 };

	dev->unit_id = 3;
	snprintf(dev->name, sizeof(dev->name), "ctl \"dev\"");
	device_add_point(dev, &p);			/* holding 0 */
	p.address      = 10;
	p.type         = VT_F32;
	p.static_value = 1.5;
	device_add_point(dev, &p);			/* holding 10-11 */
	p.space        = SPACE_COIL;
	p.type         = VT_BOOL;
	p.address      = 0;
	p.static_value = 0;
	device_add_point(dev, &p);
	return dev;
}

/* One control request with a JSON body; the response (head and body) lands in `out`. */
static bool
control(net_obs_t* obs, u16 port, const char* method, const char* path, const char* body,
	char* out, u32 cap)
{
	char request[NET_OBS_HTTP_IN + NET_OBS_HTTP_BODY + 128];

	snprintf(request, sizeof(request), "%s %s HTTP/1.1\r\nContent-Length: %zu\r\n\r\n%s", method,
		 path, strlen(body), body);
	return http_get(obs, port, request, out, cap);
}

static bool
status_is(const char* resp, int code)
{
	char prefix[16];

	snprintf(prefix, sizeof(prefix), "HTTP/1.1 %d ", code);
	return strncmp(resp, prefix, strlen(prefix)) == 0;
}

static const char*
body_of(const char* resp)
{
	const char* p = strstr(resp, "\r\n\r\n");

	return p ? p + 4 : "";
}

TEST(ObsControlIsOffByDefault)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16		port = ts_free_port();
	u16		value = 1;
	char		resp[1024];

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[9]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/anything", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 0);
}

TEST(ObsControlWritesReadOnlyPoints)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16		port = ts_free_port();
	u16		value = 0;
	static char	resp[NET_OBS_HTTP_OUT];

	DEFER(ts_defer_arena_release, &arena);
	devs[0]->points[0].read_only = true;
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, false, false);

	/* The host plays the physical side: a raw PUT writes a point clients cannot. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[9]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 9);
	ASSERT_EQ(!device_client_write(devs[0], SPACE_HOLDING, 0, 1, &value));
}

/* ---- Changing what runs: the control API asks the context through ops ---- */

static struct
{
	u32	units[4];
	u32	count;
	char	last_name[96];
	char	last_endpoint[32];
	bool	refuse;
} g_fake;

static bool
fake_has_unit(void* user, u32 unit)
{
	(void)user;
	for (u32 i = 0; i < g_fake.count; i++)
	{
		if (g_fake.units[i] == unit)
			return true;
	}
	return false;
}

static bool
fake_add(void* user, u32 unit, const char* name)
{
	(void)user;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "%s", name ? name : "(default)");
	if (g_fake.refuse)
		return false;
	g_fake.units[g_fake.count++] = unit;
	return true;
}

static bool
fake_remove(void* user, u32 unit)
{
	(void)user;
	(void)unit;
	return !g_fake.refuse;
}

static bool
fake_serve(void* user, u32 unit, const char* endpoint, bool serve)
{
	(void)user;
	(void)unit;
	snprintf(g_fake.last_endpoint, sizeof(g_fake.last_endpoint), "%s%s", serve ? "+" : "-", endpoint);
	return !g_fake.refuse;
}

static device_t*
fake_find(void* user, u32 unit)
{
	(void)user;
	(void)unit;
	return NULL;
}

static bool
fake_add_function(void* user, u32 unit, const char* name, u32 code, const char* cases)
{
	(void)user;
	(void)unit;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "%s|%u|%s", name, code, cases);
	return !g_fake.refuse;
}

static bool
fake_remove_function(void* user, u32 unit, const char* name)
{
	(void)user;
	(void)unit;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "removed %s", name);
	return !g_fake.refuse;
}

static bool
fake_add_point(void* user, u32 unit, const proto_control_point_t* point)
{
	(void)user;
	(void)unit;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "%s|%d|%u|%s|%g|%d|%g|%g|%s", point->name, (int)point->space,
		 point->address, VALUE_TYPE_NAMES[point->type], point->value, point->ranged, point->min, point->max,
		 point->unit ? point->unit : "-");
	return !g_fake.refuse;
}

static bool
fake_remove_point(void* user, u32 unit, const char* name)
{
	(void)user;
	(void)unit;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "removed %s", name);
	return !g_fake.refuse;
}

static proto_control_endpoint_t
fake_endpoint_state(void* user, const net_obs_t* from, const char* name)
{
	(void)user;
	(void)from;
	return strcmp(name, "self") == 0 ? PROTO_ENDPOINT_SELF : strcmp(name, "other") == 0 ? PROTO_ENDPOINT_OTHER : PROTO_ENDPOINT_NONE;
}

static bool
fake_add_link(void* user, const proto_control_link_t* link)
{
	(void)user;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "%s|%d|%u|%s|%u|%u", link->name, link->udp, link->framing,
		 link->host ? link->host : "-", link->port, link->unit);
	return !g_fake.refuse;
}

static bool
fake_remove_named(void* user, const char* name)
{
	(void)user;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "removed %s", name);
	return !g_fake.refuse;
}

static bool
fake_has_remote(void* user, const char* name)
{
	(void)user;
	return strcmp(name, "plc") == 0;
}

static bool
fake_modbus_object(void* user, u32 unit, proto_control_object_t kind, u32 a, u32 b, u32 c,
		   const u16* values, u32 count, bool add)
{
	(void)user;
	(void)unit;
	snprintf(g_fake.last_name, sizeof(g_fake.last_name), "%s %d|%u|%u|%u|%u|%u", add ? "add" : "remove", (int)kind, a, b, c,
		 count, count ? values[count - 1] : 0);
	return !g_fake.refuse;
}

static const char*
fake_error(void* user)
{
	(void)user;
	return "the context said \"no\"";
}

TEST(ObsControlChangesWhatRunsThroughTheContext)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	static proto_control_ops_t ops;
	u16		port = ts_free_port();
	static char	resp[NET_OBS_HTTP_OUT];

	DEFER(ts_defer_arena_release, &arena);
	g_fake = (__typeof__(g_fake)){ .units = { 9 }, .count = 1 };
	ops = (proto_control_ops_t){ .has_unit = fake_has_unit, .add_device = fake_add, .remove_device = fake_remove,
				     .serve_by = fake_serve, .find_device = fake_find, .add_function = fake_add_function,
				     .remove_function = fake_remove_function, .modbus_object = fake_modbus_object,
				     .endpoint_state = fake_endpoint_state, .add_endpoint = fake_add_link, .remove_endpoint = fake_remove_named,
				     .has_remote = fake_has_remote, .add_remote = fake_add_link, .remove_remote = fake_remove_named, .add_point = fake_add_point,
				     .remove_point = fake_remove_point, .error = fake_error };
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, false, false);
	g_control.ops = &ops;

	/* Add: 201, the name optional; a taken unit is 409; a body that is not {unit} is 400. */
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "{\"unit\":5,\"name\":\"pump\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "pump") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "{\"unit\":6}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "(default)") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "{\"unit\":5}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 409));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "{\"name\":\"x\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "{\"unit\":256}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices", "{\"unit\":7}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));

	/* Remove and assign: a unit the context does not have is 404, the unit of a device this endpoint does not serve works. */
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/9", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/77", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/endpoints/main", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_endpoint, "+main") == 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/9/endpoints/main", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(g_fake.last_endpoint, "-main") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/endpoints/main", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));

	/* Points: a flat body; space and address go together, so do min and max; a string point is not offered. */
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/points",
			  "{\"name\":\"temp\",\"space\":\"holding\",\"address\":4,\"type\":\"float32\",\"value\":21.5,"
			  "\"unit\":\"degC\",\"min\":0,\"max\":100}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "temp|3|4|float32|21.5|1|0|100|degC") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/points", "{\"name\":\"n\",\"type\":\"u16\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strncmp(g_fake.last_name, "n|4|0|u16|0|0", 13) == 0);	/* unmapped */
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/points", "{\"name\":\"n\",\"type\":\"string\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/points", "{\"name\":\"n\",\"type\":\"u16\",\"space\":\"holding\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/points", "{\"name\":\"n\",\"type\":\"u16\",\"min\":1}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/points", "{\"name\":\"n\",\"type\":\"u16\",\"mode\":\"x\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));	/* a field of another route */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0/value", "{\"value\":1,\"unit\":\"x\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));	/* and a point field on a value route */
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/9/points/temp", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(g_fake.last_name, "removed temp") == 0);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/9/points", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));	/* nothing served by this endpoint has unit 9 */

	/* Functions: the cases text arrives as a JSON string with escaped quotes; the code is 1 to 127. */
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/functions",
			  "{\"name\":\"hello\",\"code\":65,\"cases\":\"(on (modbus \\\"01\\\") (reply \\\"AA\\\"))\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "hello|65|(on (modbus \"01\") (reply \"AA\"))") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/functions", "{\"name\":\"hello\",\"code\":200,\"cases\":\"x\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/functions", "{\"name\":\"hello\",\"code\":65}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/9/functions", "{\"name\":\"h\",\"code\":65,\"cases\":\"bad \\q\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));	/* an escape the reader does not know */
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/9/functions/hello", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(g_fake.last_name, "removed hello") == 0);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/functions", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(body_of(resp), "{\"functions\":[]}") == 0);

	/* Endpoints and remotes: a network link only; the endpoint that answers cannot be removed; names are unique. */
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints",
			  "{\"name\":\"east\",\"link\":\"udp\",\"framing\":\"rtu\",\"address\":\"127.0.0.1\",\"port\":1503}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "east|1|1|127.0.0.1|1503|0") == 0);
	/* An endpoint may be an MQTT broker (framing 3 in the fake); a remote is a Modbus client and may not. */
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints",
			  "{\"name\":\"mq\",\"framing\":\"mqtt\",\"address\":\"127.0.0.1\",\"port\":1883}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "mq|0|3|127.0.0.1|1883|0") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/remotes", "{\"name\":\"mq\",\"framing\":\"mqtt\",\"unit\":1}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints", "{\"name\":\"q\",\"framing\":\"nope\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints", "{\"name\":\"other\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 409));
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints", "{\"name\":\"x\",\"link\":\"serial\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints", "{\"name\":\"x\",\"unit\":3}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));	/* a unit belongs to a remote */
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoints", "{\"name\":\"x\",\"port\":70000}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoints/self", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 409));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoints/nothing", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoints/other", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(g_fake.last_name, "removed other") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/remotes", "{\"name\":\"press\",\"address\":\"10.0.0.2\",\"unit\":4}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "press|0|0|10.0.0.2|0|4") == 0);
	ASSERT_EQ(control(&obs, port, "POST", "/api/remotes", "{\"name\":\"press\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));	/* a remote needs its unit */
	ASSERT_EQ(control(&obs, port, "POST", "/api/remotes", "{\"name\":\"plc\",\"unit\":4}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 409));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/remotes/plc", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(g_fake.last_name, "removed plc") == 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/remotes/nothing", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));

	/* Modbus objects: ids in the path, the values in the body, limits per kind. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/fifo/3", "{\"values\":[1,2,3]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "add 0|3|0|0|3|3") == 0);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/files/4/10", "{\"values\":[9]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "add 1|4|10|0|1|9") == 0);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/canopen/5/8192/1", "{\"values\":[1,255]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 201) && strcmp(g_fake.last_name, "add 2|5|8192|1|2|255") == 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/9/modbus/canopen/5/8192/1", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strncmp(g_fake.last_name, "remove 2|5|8192|1|0", 19) == 0);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/fifo/3", "{\"values\":[65536]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/canopen/5/8192/1", "{\"values\":[256]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/canopen/128/1/1", "{\"values\":[1]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/files/4", "{\"values\":[1]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/9/modbus/fifo/3", "{\"value\":1}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));

	/* A refusal is 422 with the context's own words, escaped. */
	g_fake.refuse = true;
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "{\"unit\":8}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422) && strstr(body_of(resp), "the context said \\\"no\\\"") != NULL);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/9", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
}

TEST(ObsControlReadsAndWritesDevices)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16		port = ts_free_port();
	static char	resp[NET_OBS_HTTP_OUT];

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, false, false);

	ASSERT_EQ(control(&obs, port, "GET", "/api/devices", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strstr(resp, "Content-Type: application/json") != NULL);
	ASSERT_EQ(body_of(resp),
		  "[{\"unit\":3,\"name\":\"ctl \\\"dev\\\"\"," "\"points\":{\"coil\":1,\"discrete\":0,\"input\":0,\"holding\":2}}]");

	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", " { \"values\" : [ 7 ] } ", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(body_of(resp), "{\"ok\":true}") == 0);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/0", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(body_of(resp), "{\"values\":[7]}") == 0);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/10?count=2", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(body_of(resp), "{\"values\":[16320,0]}") == 0);

	/* Bits take 0 and 1 only. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/coil/0", "{\"values\":[2]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/coil/0", "{\"values\":[1]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/coil/0", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp), "{\"values\":[1]}");

	/* Decoded values: get, host-side set; the point is then host-owned and a raw write is refused. */
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/10/value", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && strcmp(body_of(resp), "{\"value\":1.5}") == 0);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/10/value", "{\"value\": -12.25}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/10/value", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp), "{\"value\":-12.25}");
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/points?space=holding", "", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "\"pinned\":true") != NULL);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/10", "{\"values\":[1,2]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));

	/* Release: the point is writable again; nothing to release a second time; an unknown address is 404. */
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/holding/10/value", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/holding/10/value", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/holding/5/value", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/10", "{\"values\":[1,2]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0/value", "{\"values\":[1]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));

	/* Errors: unknown unit/space/path, wrong method, undefined address, bad numbers and JSON. */
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/9/holding/0", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/flash/0", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "GET", "/api/nothing", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/holding/0", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/5", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422) && strstr(resp, "\"error\"") != NULL);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/70000", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/holding/0?count=126", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/coil/0?count=2001", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[1,", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[65536]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[0x10]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[1],\"values\":[2]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(obs.metrics.control_requests[0] > 0 && obs.metrics.control_requests[1] > 0);
}

TEST(ObsControlSetsAndClearsServerFaults)
{
	arena_t*		arena = ARENA_ALLOC();
	device_t*		devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16			port = ts_free_port();
	static char		resp[NET_OBS_HTTP_OUT];

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, true, false);

	ASSERT_EQ(control(&obs, port, "GET", "/api/endpoint/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp), "{\"faults\":[]}");
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/delay", "{\"delay_ms\":250,\"percent\":40}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/drop", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	obs.link.fired[NET_LINK_DROP] = 3;
	ASSERT_EQ(control(&obs, port, "GET", "/api/endpoint/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp),
		  "{\"faults\":[{\"kind\":\"delay\",\"percent\":40,\"scheduled\":false,\"delay_ms\":250,\"fired\":0},"
		  "{\"kind\":\"drop\",\"percent\":100,\"scheduled\":false,\"fired\":3}]}");
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/corrupt", "{\"mode\":\"pdu\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/disconnect", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(obs.link.present, 0xF);
	ASSERT_EQ(control(&obs, port, "GET", "/api/endpoint/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "{\"kind\":\"corrupt\",\"percent\":100,\"scheduled\":false,\"mode\":\"pdu\",\"fired\":0}") != NULL);
	/* Device faults are untouched. */
	ASSERT_EQ(devs[0]->faults.present, 0);

	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoint/faults/drop", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && (obs.link.present & (1u << NET_LINK_DROP)) == 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoint/faults/drop", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoint/faults/error", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));

	/* Validation. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/error", "{\"code\":6}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(strstr(resp, "an endpoint fault is one of delay, drop, disconnect, corrupt or restart") != NULL);
	/* The restart of an endpoint takes delay_ms as its down time; a device restart has none. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/restart", "{\"delay_ms\":60001}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/drop", "{\"delay_ms\":5}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/restart", "{\"delay_ms\":5}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/mystery", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/delay", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/delay", "{\"delay_ms\":0}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/delay", "{\"delay_ms\":60001}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/drop", "{\"percent\":101}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/drop", "{\"delay_ms\":5}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/corrupt", "{\"mode\":\"register\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(strstr(resp, "only corrupt mode pdu applies") != NULL);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/corrupt", "{\"mode\":\"nope\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));

	/* Methods and paths. */
	ASSERT_EQ(control(&obs, port, "POST", "/api/endpoint/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(control(&obs, port, "GET", "/api/endpoint/faults/drop", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(control(&obs, port, "GET", "/api/endpoint/faults/drop/x", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));

	/* Disconnect needs connections. */
	g_control.tcp_like = false;
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/disconnect", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(strstr(resp, "TCP-like transports only") != NULL);
	ASSERT_EQ(obs.metrics.control_requests[0] > 0 && obs.metrics.control_requests[1] > 0);
}

TEST(ObsControlSetsListsAndClearsTheEndpointRestart)
{
	arena_t*		arena = ARENA_ALLOC();
	device_t*		devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16			port = ts_free_port();
	static char		resp[NET_OBS_HTTP_OUT];

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "udp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, true, false);
	g_control.tcp_like = false;	/* restart applies to every mode */

	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/restart", "{\"delay_ms\":250,\"percent\":10}",
			  resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	obs.link.fired[NET_LINK_RESTART] = 2;
	obs.link.restart.down            = true;
	obs.link.restart.failures        = 4;
	ASSERT_EQ(control(&obs, port, "GET", "/api/endpoint/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp),
		  "{\"faults\":[{\"kind\":\"restart\",\"percent\":10,\"scheduled\":false,\"delay_ms\":250,"
		  "\"down\":true,\"reopen_failures\":4,\"fired\":2}]}");
	ASSERT_EQ(control(&obs, port, "PUT", "/api/endpoint/faults/restart", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(obs.link.by_kind[NET_LINK_RESTART].delay_ms, 0);
	ASSERT_EQ(obs.link.by_kind[NET_LINK_RESTART].percent, 100);
	ASSERT_EQ(devs[0]->faults.present, 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoint/faults/restart", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(obs.link.present, 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/endpoint/faults/restart", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
}

TEST(ObsControlSetsAndClearsFaults)
{
	arena_t*		arena = ARENA_ALLOC();
	device_t*		devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16			port = ts_free_port();
	static char		resp[NET_OBS_HTTP_OUT];
	rng_t			rng;
	static const u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8			out[260];
	fault_decision_t	decision;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, true, false);
	rng_seed(&rng, 1);

	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 1, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, 0);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/error", "{\"code\":6}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 2, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, 6);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp),
		  "{\"faults\":[{\"kind\":\"error\",\"percent\":100," "\"scheduled\":false,\"code\":6}],\"custom\":[]}");

	/* A later PUT replaces the kind; percent 0 never fires. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/error", "{\"code\":4,\"percent\":0}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 3, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, 0);

	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/error", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && (devs[0]->faults.present & FAULT_BIT(FAULT_ERROR)) == 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/error", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp), "{\"faults\":[],\"custom\":[]}");

	/* Every kind takes its own fields and validates like the config. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/delay", "{\"delay_ms\":250}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 4, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.delay_ms, 250);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/drop", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 5, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.drop);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/corrupt", "{\"mode\":\"register\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && devs[0]->faults.by_kind[FAULT_CORRUPT].corrupt_mode == FAULT_CORRUPT_REGISTER);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/disconnect", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/restart", "{\"percent\":0}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/sensor-disconnect", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/delay", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/delay", "{\"delay_ms\":0}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/delay", "{\"delay_ms\":60001}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	/* The code is optional: without it Modbus answers exception 04. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/error", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 6, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, EXC_SLAVE_DEVICE_FAILURE);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/error", "{\"code\":9}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/error", "{\"code\":12}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/drop", "{\"percent\":101}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/drop", "{\"delay_ms\":5}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/corrupt", "{\"mode\":\"nope\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/mystery", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults/drop", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));

	/* Transport rules: no checksum in MBAP, no disconnect without connections. */
	g_control.tcp_like = false;
	g_control.mbap     = true;
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/disconnect", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/corrupt", "{\"mode\":\"checksum\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
}

static bool
noop_handler(void* user, device_t* dev, const fault_target_t* target, const fault_request_t* request, bool fired)
{
	(void)user;
	(void)dev;
	(void)target;
	(void)request;
	(void)fired;
	return true;
}

TEST(ObsControlListsAndClearsCustomFaults)
{
	arena_t*		arena = ARENA_ALLOC();
	device_t*		devs[] = { make_control_device(arena) };
	static net_obs_t	obs;
	u16			port = ts_free_port();
	static char		resp[NET_OBS_HTTP_OUT];
	fault_custom_t		a = fault_custom_defaults();
	fault_custom_t		b = fault_custom_defaults();
	fault_custom_t		c = fault_custom_defaults();

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, true, false);

	snprintf(a.name, sizeof(a.name), "dec-1");
	a.every   = 4;
	a.fire    = 2;
	a.fc_count = 2;
	a.fcs[0]  = 3;
	a.fcs[1]  = 4;
	a.address_filter = true;
	a.address_first  = 0;
	a.address_last   = 9;
	a.fn = noop_handler;
	snprintf(b.name, sizeof(b.name), "pt");
	b.percent = 25;
	b.target.kind    = FAULT_TARGET_POINT;
	b.target.space   = SPACE_HOLDING;
	b.target.address = 10;
	b.fn = noop_handler;
	snprintf(c.name, sizeof(c.name), "sch");
	c.schedule_count = 2;
	c.schedule[0] = (trigger_step_t){ .after_ms = 100, .count = 3 };
	c.schedule[1] = (trigger_step_t){ .after_ms = 500, .count = 1 };
	c.fn = noop_handler;
	ASSERT_EQ(fault_custom_check(&a) == NULL && fault_custom_check(&b) == NULL && fault_custom_check(&c) == NULL);
	ASSERT_EQ(device_install_custom_fault(devs[0], &a));
	ASSERT_EQ(device_install_custom_fault(devs[0], &b));
	ASSERT_EQ(device_install_custom_fault(devs[0], &c));

	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp),
		  "{\"faults\":[],\"custom\":["
		  "{\"name\":\"dec-1\",\"target\":{\"kind\":\"device\"},\"trigger\":\"every\",\"every\":4,\"fire\":2,"
		  "\"function_codes\":[3,4],\"address_first\":0,\"address_last\":9},"
		  "{\"name\":\"pt\",\"target\":{\"kind\":\"point\",\"space\":\"holding\",\"address\":10},"
		  "\"trigger\":\"percent\",\"percent\":25,\"function_codes\":[]},"
		  "{\"name\":\"sch\",\"target\":{\"kind\":\"device\"},\"trigger\":\"schedule\","
		  "\"schedule\":[{\"after_ms\":100,\"count\":3},{\"after_ms\":500,\"count\":1}],\"function_codes\":[]}]}");

	/* Clearing by name; an unknown name answers like an unset built-in kind. */
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/pt", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(devs[0]->custom_faults.count, 2);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/pt", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(body_of(resp), "{\"error\":\"fault is not set\"}");
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/an-extremely-long-name-that-cannot-exist",
			  "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));

	/* A handler cannot be sent: no create or update, no other method. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/new", "{\"percent\":10}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405) && strstr(resp, "set them in the config or the library") != NULL);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(control(&obs, port, "POST", "/api/devices/3/faults/custom/sch", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(devs[0]->custom_faults.count, 2);

	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/dec-1", "", resp, sizeof(resp)));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/sch", "", resp, sizeof(resp)));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp), "{\"faults\":[],\"custom\":[]}");
}

TEST(ObsControlLimitsAndCountsRequests)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16		port = ts_free_port();
	u16		value = 0;
	static char	resp[NET_OBS_HTTP_OUT];
	static char	full[NET_OBS_HTTP_BODY + 1];
	static const char head[] = "PUT /api/devices/3/holding/0 HTTP/1.1\r\ncontent-length: 14\r\n\r\n";
	int		fd;
	u32		len = 0;
	u64		deadline;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	enable_control(&obs, false, false);

	ASSERT_EQ(http_get(&obs, port, "PUT /api/devices/3/holding/0 HTTP/1.1\r\nContent-Length: 1025\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 413));
	ASSERT_EQ(http_get(&obs, port, "PUT /api/devices/3/holding/0 HTTP/1.1\r\nContent-Length: abc\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));

	/* A body of exactly the limit is accepted. */
	memset(full, ' ', NET_OBS_HTTP_BODY);
	memcpy(full, "{\"values\":[4]}", 14);
	full[NET_OBS_HTTP_BODY] = '\0';
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", full, resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 4);

	/* A body that arrives after the head is waited for. */
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0 && send(fd, head, sizeof(head) - 1, MSG_NOSIGNAL) == (ssize_t)sizeof(head) - 1);
	for (u32 i = 0; i < 5; i++)
		(void)net_poll(&obs, NULL, 0, 10);
	ASSERT_EQ(send(fd, "{\"values\":[5]}", 14, MSG_NOSIGNAL), 14);
	deadline = os_now_ms() + 2000;
	while (os_now_ms() < deadline && len == 0)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)net_poll(&obs, NULL, 0, 5);
		if (poll(&pfd, 1, 0) > 0)
			len = (u32)recv(fd, resp, sizeof(resp) - 1, 0);
	}
	resp[len] = '\0';
	ASSERT_EQ(len > 0 && status_is(resp, 200));
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 5);

	/* Two ok (the full body and the split one), two errors (413 and 400). */
	ASSERT_EQ(http_get(&obs, port, "GET /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "\nelk_control_requests_total{result=\"ok\"} 2\n") != NULL);
	ASSERT_EQ(strstr(resp, "\nelk_control_requests_total{result=\"error\"} 2\n") != NULL);
}
#endif

/* Host, Origin and web page checks go through net_obs_http_feed() directly: no sockets. */
static struct net_http_conn_t g_conn;

static int
feed_status(net_obs_t* obs, const char* request)
{
	int code = 0;

	memset(&g_conn, 0, offsetof(struct net_http_conn_t, in));
	g_conn.fd = OS_SOCKET_INVALID;
	snprintf(g_conn.in, sizeof(g_conn.in), "%s", request);
	g_conn.in_len = (u32)strlen(request);
	if (!net_obs_http_feed(obs, &g_conn) || !g_conn.writing)
		return -1;
	if (g_conn.out_size < sizeof(g_conn.out))
		g_conn.out[g_conn.out_size] = '\0';	/* the buffer keeps older, longer responses */
	sscanf(g_conn.out, "HTTP/1.1 %d", &code);
	return code;
}

static void
guarded_obs(net_obs_t* obs, device_t** devs, const char* bind, const char* allowed, bool ui)
{
	obs_init(obs, "tcp", devs, 1, NULL, 0);
	enable_control(obs, false, false);
	obs->control.ui      = ui;
	snprintf(obs->control.bind, sizeof(obs->control.bind), "%s", bind);
	snprintf(obs->control.allowed_hosts, sizeof(obs->control.allowed_hosts), "%s", allowed);
}

TEST(ObsHostCheckProtectsApiAndPage)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 1, "a") };
	net_obs_t	obs;

	DEFER(ts_defer_arena_release, &arena);
	/* Loopback bind: only loopback names. */
	guarded_obs(&obs, devs, "127.0.0.1", "", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: localhost:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nhost: LOCALHOST\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 127.0.0.1:1\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: [::1]:9102\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.0\r\n\r\n"), 200);	/* no Host */
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: evil.example\r\n\r\n"),
		  403);
	ASSERT_EQ(strstr(g_conn.out, "{\"error\":\"host not allowed\"}") != NULL);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: localhost.evil.example\r\n\r\n"),
		  403);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 10.0.0.5\r\n\r\n"), 403);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: [fe80::1]:9102\r\n\r\n"),
		  403);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: \r\n\r\n"), 403);
	ASSERT_EQ(feed_status(&obs, "GET / HTTP/1.1\r\nHost: evil.example\r\n\r\n"), 403);
	ASSERT_EQ(feed_status(&obs, "GET / HTTP/1.1\r\nHost: localhost:9102\r\n\r\n"), 200);
	/* Probes are never checked. */
	ASSERT_EQ(feed_status(&obs, "GET /healthz HTTP/1.1\r\nHost: evil.example\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /readyz HTTP/1.1\r\nHost: evil.example\r\n\r\n"), 503);
	ASSERT_EQ(feed_status(&obs, "GET /metrics HTTP/1.1\r\nHost: prometheus.svc:9102\r\n\r\n"),
		  200);

	/* A specific bind address is accepted, other IPs are not. */
	guarded_obs(&obs, devs, "192.168.1.5", "", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 192.168.1.5:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 192.168.1.6\r\n\r\n"), 403);
	guarded_obs(&obs, devs, "fe80::1", "", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: [fe80::1]:9102\r\n\r\n"), 200);

	/* A bind that is a host name is the name the Host header must carry (loopback names always pass);
	 * a client using the resolved IP address needs (allowed-host). */
	guarded_obs(&obs, devs, "myhost.lab", "", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: myhost.lab:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: MyHost.Lab\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: localhost:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: other.lab\r\n\r\n"), 403);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: myhost.lab.evil.example\r\n\r\n"),
		  403);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 10.0.0.5\r\n\r\n"), 403);
	guarded_obs(&obs, devs, "localhost", "", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: localhost:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: evil.example\r\n\r\n"),
		  403);

	/* A wildcard bind accepts any IP literal, but a name only when allowed. */
	guarded_obs(&obs, devs, "0.0.0.0", "sim.lab,Elk", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 10.1.2.3:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: [fd00::5]:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: SIM.lab:80\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: elk\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: other.lab\r\n\r\n"), 403);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 10.1.2.3.evil.example\r\n\r\n"),
		  403);
	guarded_obs(&obs, devs, "::", "", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: [fd00::5]\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: sim.lab\r\n\r\n"), 403);
}

TEST(ObsOriginCheckProtectsStateChanges)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 1, "a") };
	net_obs_t	obs;
	static const char put[] = "PUT /api/devices/1/holding/0 HTTP/1.1\r\nContent-Length: 14\r\n";
	char		request[512];
	u16		value = 0;

	DEFER(ts_defer_arena_release, &arena);
	guarded_obs(&obs, devs, "127.0.0.1", "", true);
#define PUT_WITH(headers) \
	(snprintf(request, sizeof(request), "%s%s\r\n{\"values\":[9]}", put, headers), feed_status(&obs, request))
	/* Rejected first: none of these may write. */
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://localhost:9103\r\n"
			   "Content-Type: application/json\r\n") == 403);
	ASSERT_EQ(strstr(g_conn.out, "{\"error\":\"origin not allowed\"}") != NULL);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://evil.example\r\n"
			   "Content-Type: application/json\r\n") == 403);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: https://localhost:9102\r\n"
			   "Content-Type: application/json\r\n") == 403);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: null\r\nContent-Type: application/json\r\n"), 403);
	/* Same origin but a form content type, or none, cannot be a fetch of ours. */
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://localhost:9102\r\n"
			   "Content-Type: text/plain\r\n") == 403);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://localhost:9102\r\n"
			   "Content-Type: application/x-www-form-urlencoded\r\n") == 403);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://localhost:9102\r\n") == 403);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://localhost:9102\r\n"
			   "Content-Type: application/jsonx\r\n") == 403);
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 0);
	/* Accepted: no Origin (curl, scripts), or the page's own origin with JSON. */
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\n"), 200);
	ASSERT_EQ(PUT_WITH("Host: localhost:9102\r\nOrigin: http://localhost:9102\r\n"
			   "Content-Type: application/json\r\n") == 200);
	ASSERT_EQ(PUT_WITH("host: LocalHost:9102\r\norigin: http://localhost:9102\r\n"
			   "content-type: Application/JSON; charset=utf-8\r\n") == 200);
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 9);
	/* Reads are not state changes; a cross-origin delete is. */
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: localhost:9102\r\n"
				    "Origin: http://evil.example\r\n\r\n") == 200);
	ASSERT_EQ(feed_status(&obs, "DELETE /api/devices/1/faults/drop HTTP/1.1\r\nHost: localhost:9102\r\n"
				    "Origin: http://evil.example\r\nContent-Type: application/json\r\n\r\n") == 403);
#undef PUT_WITH
}

TEST(ObsServesWebPageOnlyWithUi)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 1, "a") };
	net_obs_t	obs;
	char		want[32];

	DEFER(ts_defer_arena_release, &arena);
	guarded_obs(&obs, devs, "127.0.0.1", "", false);
	ASSERT_EQ(feed_status(&obs, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"), 404);
	ASSERT_EQ(g_conn.ext, NULL);

	guarded_obs(&obs, devs, "127.0.0.1", "", true);
	ASSERT_EQ(feed_status(&obs, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n"), 200);
	ASSERT_EQ(g_conn.ext != NULL && g_conn.ext_len > 100);
	ASSERT_EQ(strstr(g_conn.out, "Content-Type: text/html; charset=utf-8\r\n") != NULL);
	ASSERT_EQ(strstr(g_conn.out, "Cache-Control: no-store\r\n") != NULL);
	ASSERT_EQ(strstr(g_conn.out, "X-Content-Type-Options: nosniff\r\n") != NULL);
	ASSERT_EQ(strstr(g_conn.out, "X-Frame-Options: DENY\r\n") != NULL);
	ASSERT_EQ(strstr(g_conn.out, "Content-Security-Policy: default-src 'self'; ") != NULL);
	ASSERT_EQ(strstr(g_conn.out, "frame-ancestors 'none'") != NULL);
	/* The body is not in out[]: the head ends the buffer and the page is sent from ext. */
	ASSERT_EQ((void*)strstr(g_conn.out, "\r\n\r\n"), g_conn.out + g_conn.out_size - 4);
	ASSERT_EQ(g_conn.ext, "<!doctype html>", 15);
	snprintf(want, sizeof(want), "Content-Length: %u\r\n", g_conn.ext_len);
	ASSERT_EQ(strstr(g_conn.out, want) != NULL);
	/* The page also answers under /index.html; HEAD gets the head only. */
	ASSERT_EQ(feed_status(&obs, "GET /index.html HTTP/1.1\r\nHost: localhost\r\n\r\n") == 200 && g_conn.ext != NULL);
	ASSERT_EQ(feed_status(&obs, "HEAD / HTTP/1.1\r\nHost: localhost\r\n\r\n") == 200 && g_conn.ext == NULL);
	ASSERT_EQ(feed_status(&obs, "GET /other HTTP/1.1\r\nHost: localhost\r\n\r\n"), 404);
	ASSERT_EQ(feed_status(&obs, "POST / HTTP/1.1\r\nHost: localhost\r\n\r\n"), 405);
	ASSERT_EQ(feed_status(&obs, "GET / HTTP/1.1\r\nHost: evil.example\r\n\r\n") == 403 && g_conn.ext == NULL);
}

TEST(ObsListsPointsInPages)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { device_new(arena, 0) };
	device_t*	big = device_new(arena, 0);
	net_obs_t	obs;
	point_t		p = { .kind = POINT_STATIC, .space = SPACE_HOLDING, .type = VT_U16 };
	u32		seen = 0;
	u32		from = 0;
	char		request[160];

	DEFER(ts_defer_arena_release, &arena);
	devs[0]->unit_id = 3;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);		/* holding 0 */
	p.address = 10;
	p.type    = VT_F32;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);		/* holding 10-11 */
	p.space   = SPACE_COIL;
	p.type    = VT_BOOL;
	p.address = 0;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);
	p = (point_t){ .kind = POINT_STATIC, .space = SPACE_HOLDING, .type = VT_U16 };
	guarded_obs(&obs, devs, "127.0.0.1", "", false);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out,
			 "{\"points\":[{\"address\":0,\"name\":\"\",\"registers\":1,\"type\":\"u16\","
			 "\"kind\":\"static\",\"pinned\":false,\"readable\":false,\"read_only\":false,"
			 "\"word_order\":\"high-first\",\"byte_order\":\"big\"},"
			 "{\"address\":10,\"name\":\"\",\"registers\":2,\"type\":\"float32\"") != NULL);
	ASSERT_EQ(strstr(g_conn.out, "],\"next\":null}") != NULL);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=coil HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out, "\"type\":\"bit\"") != NULL);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=input HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out, "{\"points\":[],\"next\":null}") != NULL);
	/* A page stops at `limit`; `next` is where the following page starts. */
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding&limit=1 HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out, "],\"next\":10}") != NULL);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?limit=1&space=holding&from=10 HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out, "{\"points\":[{\"address\":10,") != NULL &&
		  strstr(g_conn.out, "],\"next\":null}") != NULL);
	/* Bad requests are refused, never truncated. */
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/9/points?space=holding HTTP/1.1\r\n\r\n"),
		  404);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points HTTP/1.1\r\n\r\n"), 400);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=tape HTTP/1.1\r\n\r\n"), 400);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding&limit=201 HTTP/1.1\r\n\r\n"),
		  400);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding&limit=0 HTTP/1.1\r\n\r\n"),
		  400);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding&from=65536 HTTP/1.1\r\n\r\n"),
		  400);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points/x?space=holding HTTP/1.1\r\n\r\n"),
		  404);
	ASSERT_EQ(feed_status(&obs, "POST /api/devices/3/points?space=holding HTTP/1.1\r\nContent-Length: 0\r\n\r\n"),
		  405);

	/* The most points a device can have, walked page by page at the largest limit. */
	big->unit_id = 4;
	for (u32 a = 0; a < DEVICE_MAX_POINTS; a++)
	{
		p.address = a;
		ASSERT_EQ(device_add_point(big, &p), NULL);
	}
	devs[0] = big;
	guarded_obs(&obs, devs, "127.0.0.1", "", false);
	for (;;)
	{
		const char* next;

		snprintf(request, sizeof(request),
			 "GET /api/devices/4/points?space=holding&from=%u&limit=200 HTTP/1.1\r\n\r\n", from);
		ASSERT_EQ(feed_status(&obs, request), 200);
		for (const char* q = g_conn.out; (q = strstr(q, "{\"address\":")) != NULL; q++)
			seen++;
		next = strstr(g_conn.out, "],\"next\":");
		ASSERT_EQ(next != NULL);
		if (strncmp(next, "],\"next\":null}", 14) == 0)
			break;
		ASSERT_EQ(sscanf(next + 9, "%u", &from), 1);
	}
	ASSERT_EQ(seen, DEVICE_MAX_POINTS);
}

TEST(ObsPointNotesAreListedAndNeverOverflowAPage)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { device_new(arena, 0) };
	net_obs_t	obs;
	char		note[DEVICE_NOTE_MAX + 1];
	point_t		p = { .kind = POINT_STATIC, .space = SPACE_HOLDING, .type = VT_U16, .note = "Setpoint \"x\"",
		      .unit = "bar", .has_range = true, .range_min = 0, .range_max = 100 };
	u32		seen = 0;
	u32		from = 0;
	char		request[160];

	DEFER(ts_defer_arena_release, &arena);
	devs[0]->unit_id = 3;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);
	p.address = 1;
	p.note    = NULL;
	p.unit = NULL;
	p.has_range = false;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);
	guarded_obs(&obs, devs, "127.0.0.1", "", false);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out, "\"byte_order\":\"big\",\"min\":0,\"max\":100,\"unit\":\"bar\",\"note\":\"Setpoint \\\"x\\\"\"},{\"address\":1,") != NULL);
	ASSERT_EQ((void*)strstr(g_conn.out, "\"note\""), strstr(g_conn.out, "\"note\":\"Setpoint"));

	/* The longest notes, all control bytes (six bytes each once escaped): pages end early. */
	memset(note, 1, DEVICE_NOTE_MAX - 1);
	note[DEVICE_NOTE_MAX - 1] = '\0';
	p.note = note;
	for (u32 a = 2; a < 400; a++)
	{
		p.address = a;
		ASSERT_EQ(device_add_point(devs[0], &p), NULL);
	}
	p.address = 400;
	memset(note, 'x', DEVICE_NOTE_MAX);
	note[DEVICE_NOTE_MAX] = '\0';
	ASSERT_EQ(device_add_point(devs[0], &p) != NULL);	/* 128 bytes: refused */
	for (;;)
	{
		const char* next;

		snprintf(request, sizeof(request),
			 "GET /api/devices/3/points?space=holding&from=%u&limit=200 HTTP/1.1\r\n\r\n", from);
		ASSERT_EQ(feed_status(&obs, request), 200);
		for (const char* q = g_conn.out; (q = strstr(q, "{\"address\":")) != NULL; q++)
			seen++;
		next = strstr(g_conn.out, "],\"next\":");
		ASSERT_EQ(next != NULL);
		if (strncmp(next, "],\"next\":null}", 14) == 0)
			break;
		ASSERT_EQ(sscanf(next + 9, "%u", &from), 1);
	}
	ASSERT_EQ(seen, 400);
}

TEST(ObsWebPageHasTheMainElements)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_device(arena, 1, "a") };
	net_obs_t	obs;
	static const char* const ids[] = {
		"id=\"device\"", "id=\"tabs\"", "id=\"points\"", "id=\"refresh\"", "id=\"pause\"",
		"id=\"faults\"", "id=\"actions\"", "id=\"actions_panel\"", "id=\"message\"", "id=\"views\"", "id=\"every\"", "id=\"plot\"", "id=\"plotview\"", "id=\"legend\"",
		"id=\"rate\"", "id=\"zoomin\"", "id=\"zoomout\"", "id=\"winlabel\"", "id=\"live\"", "id=\"pscroll\"", "id=\"measure\"", "id=\"padd\"", "id=\"padd_space\"", "id=\"padd_list\"", "id=\"padd_go\"", "id=\"graph\"", "id=\"overview_page\"", "id=\"device_page\"", "id=\"ptable\"", "id=\"werr\"", ">Pin</th>", "id=\"slide\"", "id=\"slide_rel\"", "id=\"pre_go\"", "id=\"m_dev_add\"", "id=\"m_dev_rm\"", "id=\"m_pt_add\"", "id=\"m_fn_add\"", "id=\"m_ep_add\"", "id=\"m_fifo_add\"", "id=\"csv_win\"", "id=\"csv_all\"", ".grow { flex: 1; }", "#kpis {", "/api/endpoints", "</html>",
	};

	DEFER(ts_defer_arena_release, &arena);
	guarded_obs(&obs, devs, "127.0.0.1", "", true);
	ASSERT_EQ(feed_status(&obs, "GET / HTTP/1.1\r\nHost: localhost\r\n\r\n") == 200 && g_conn.ext != NULL);
	for (u32 i = 0; i < sizeof(ids) / sizeof(ids[0]); i++)
	{
		bool found = false;

		for (u32 at = 0; at + strlen(ids[i]) <= g_conn.ext_len && !found; at++)
			found = memcmp(g_conn.ext + at, ids[i], strlen(ids[i])) == 0;
		ASSERT_EQ(found);
	}
}

TEST(ObsValidatesAllowedHostLists)
{
	ASSERT_EQ(net_obs_hosts_valid(NULL) && net_obs_hosts_valid(""));
	ASSERT_EQ(net_obs_hosts_valid("a") && net_obs_hosts_valid("sim-1.lab,b_c,10.0.0.1"));
	ASSERT_EQ(net_obs_hosts_valid("a,b,c,d,e,f,g,h"));
	ASSERT_EQ(!net_obs_hosts_valid("a,b,c,d,e,f,g,h,i"));
	ASSERT_EQ(!net_obs_hosts_valid(",a") && !net_obs_hosts_valid("a,") && !net_obs_hosts_valid("a,,b"));
	ASSERT_EQ(!net_obs_hosts_valid("a:80") && !net_obs_hosts_valid("a b") && !net_obs_hosts_valid("[::1]"));
}

#ifndef _WIN32	/* real loopback sockets, socket pairs and POSIX descriptors */

/* The counters under test, read from /metrics text. */
typedef struct wire_counts_t wire_counts_t;
struct wire_counts_t
{
	u64	frames[2];
	u64	bytes[2];
};

static u64
metric_value(const char* text, const char* name, const char* direction)
{
	char		line[96];
	const char*	at;

	snprintf(line, sizeof(line), "\n%s{direction=\"%s\"} ", name, direction);
	at = strstr(text, line);
	return at ? strtoull(at + strlen(line), NULL, 10) : (u64)-1;
}

static wire_counts_t
wire_counts(elk_t* ctx, const char* endpoint)
{
	static char	text[40000];
	wire_counts_t	c = { { (u64)-1, (u64)-1 }, { (u64)-1, (u64)-1 } };

	if (elk_endpoint_metrics(ctx, endpoint, text, sizeof(text), NULL) != ELK_OK)
		return c;
	c.frames[0] = metric_value(text, "elk_frames_total", "received");
	c.frames[1] = metric_value(text, "elk_frames_total", "sent");
	c.bytes[0]  = metric_value(text, "elk_bytes_total", "received");
	c.bytes[1]  = metric_value(text, "elk_bytes_total", "sent");
	return c;
}

/* Steps the endpoint until fd is readable. */
static bool
wire_pump(elk_t* ctx, int fd)
{
	u64 deadline = os_now_ms() + 2000;

	while (os_now_ms() < deadline)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)elk_step(ctx, 1);
		if (poll(&pfd, 1, 0) > 0)
			return true;
	}
	return false;
}

static const u8 WIRE_READ[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

static void
wire_setup(elk_t* ctx)
{
	elk_point_t	p   = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 0x1234 };

	ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "wire", .ids = { ELK_MODBUS_UNIT(3) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, "wire", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, "wire", "ep"), ELK_OK);
}

TEST(ObsCountsFramesAndBytesOnTcp)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o = { 0 };
	wire_counts_t		c;
	u8			resp[MODBUS_MAX_PDU];
	u32			len = 0;
	int			fd;

	wire_setup(ts_ctx);
	o.name = "ep";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	for (u16 tid = 1; tid <= 3; tid++)
	{
		ASSERT_EQ(ts_mbap_send(fd, 3, tid, WIRE_READ, sizeof(WIRE_READ)));
		ASSERT_EQ(wire_pump(ts_ctx, fd));
		ASSERT_EQ(ts_mbap_recv(fd, 3, tid, resp, &len, 1000));
	}
	c = wire_counts(ts_ctx, endpoint);
	ASSERT_EQ(c.frames[0], 3);
	ASSERT_EQ(c.frames[1], 3);
	ASSERT_EQ(c.bytes[0], 3 * 12);	/* 7 byte MBAP header + 5 byte PDU */
	ASSERT_EQ(c.bytes[1], 3 * 11);	/* 7 + 4 */
}

TEST(ObsCountsFramesAndBytesOnUdp)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o = { 0 };
	wire_counts_t		c;
	u8			resp[MODBUS_MAX_PDU];
	u32			len = 0;
	int			fd;

	wire_setup(ts_ctx);
	o.name = "ep";
	o.link.kind = ELK_LINK_UDP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	o.link.udp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	fd = ts_udp_loopback(o.link.udp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	for (u16 tid = 1; tid <= 2; tid++)
	{
		ASSERT_EQ(ts_mbap_send(fd, 3, tid, WIRE_READ, sizeof(WIRE_READ)));
		ASSERT_EQ(wire_pump(ts_ctx, fd));
		ASSERT_EQ(ts_udp_mbap_recv(fd, 3, tid, resp, &len, 1000));
	}
	c = wire_counts(ts_ctx, endpoint);
	ASSERT_EQ(c.frames[0], 2);
	ASSERT_EQ(c.frames[1], 2);
	ASSERT_EQ(c.bytes[0], 2 * 12);
	ASSERT_EQ(c.bytes[1], 2 * 11);
}

TEST(ObsCountsFramesAndBytesOnTheSerialLine)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o = { 0 };
	wire_counts_t		c;
	u8			resp[MODBUS_MAX_PDU];
	u8			addr = 0;
	u32			len = 0;
	int			pair[2];

	wire_setup(ts_ctx);
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	DEFER(ts_defer_close_fd, &pair[0]);
	DEFER(ts_defer_close_fd, &pair[1]);
	o.name = "ep";
	o.link.kind = ELK_LINK_FD; o.framing = ELK_FRAMING_MODBUS_RTU;
	o.link.fd.fd           = pair[1];
	o.modbus.frame_gap_ms = 2;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	for (u32 i = 0; i < 2; i++)
	{
		ASSERT_EQ(ts_rtu_send(pair[0], 3, WIRE_READ, sizeof(WIRE_READ), true));
		ASSERT_EQ(wire_pump(ts_ctx, pair[0]));
		ASSERT_EQ(ts_rtu_recv(pair[0], &addr, resp, &len, 500, true));
	}
	c = wire_counts(ts_ctx, endpoint);
	ASSERT_EQ(c.frames[0], 2);
	ASSERT_EQ(c.frames[1], 2);
	ASSERT_EQ(c.bytes[0], 2 * 8);	/* unit, 5 byte PDU, CRC */
	ASSERT_EQ(c.bytes[1], 2 * 7);	/* unit, 4 byte PDU, CRC */
}

static size_t
drop_sent_frames(void* user, elk_t* ctx, const char* endpoint, elk_frame_t* frame)
{
	(void)ctx;
	(void)user;
	(void)endpoint;
	return frame->direction == ELK_FRAME_SENT ? 0 : frame->size;
}

TEST(ObsDoesNotCountSentFramesTheHookDrops)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o = { 0 };
	wire_counts_t		c;
	int			fd;

	wire_setup(ts_ctx);
	o.name = "ep";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(elk_endpoint_set_frame_hook(ts_ctx, endpoint, drop_sent_frames, NULL), ELK_OK);
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 3, 1, WIRE_READ, sizeof(WIRE_READ)));
	for (u64 deadline = os_now_ms() + 2000; wire_counts(ts_ctx, endpoint).frames[0] != 1 && os_now_ms() < deadline;)
		(void)elk_step(ts_ctx, 5);
	for (u32 i = 0; i < 5; i++)	/* give a reply, if any, time to go out */
		(void)elk_step(ts_ctx, 5);
	c = wire_counts(ts_ctx, endpoint);
	ASSERT_EQ(c.frames[0], 1);
	ASSERT_EQ(c.frames[1], 0);
	ASSERT_EQ(c.bytes[0], 12);
	ASSERT_EQ(c.bytes[1], 0);
}
#endif
