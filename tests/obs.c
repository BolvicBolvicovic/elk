/* Observability: request metrics, Prometheus rendering and the HTTP endpoint, driven in-process. */
#define _GNU_SOURCE
#include "vtest.h"
#include "net/net_common.h"
#include "net/net_obs.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "vlib/arena.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include "tests/tests_utils/test_support.h"
#ifndef _WIN32
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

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
	ASSERT_EQ(net_obs_init(&obs, "tcp", devs, 2, NULL, 0), 0);
	net_obs_request(&obs, "peer", devs[0], 1, 3, OK_RESP, sizeof(OK_RESP), &delayed);
	net_obs_request(&obs, "peer", devs[1], 2, 3, EXC_RESP, sizeof(EXC_RESP), NULL);
	net_obs_request(&obs, "peer", devs[1], 2, 6, OK_RESP, sizeof(OK_RESP), &dropped);
	net_obs_request(&obs, NULL, NULL, 0, 6, NULL, 0, NULL);		/* broadcast */
	net_obs_rejected(&obs);
	net_obs_connection(&obs, true);
	net_obs_connection(&obs, true);
	net_obs_connection(&obs, false);

	ASSERT_EQ(obs.metrics.requests_by_fc[3] == 2 && obs.metrics.requests_by_fc[6] == 2);
	ASSERT_EQ(obs.metrics.responses[NET_RESULT_OK] == 1 &&
		  obs.metrics.responses[NET_RESULT_EXCEPTION] == 1 &&
		  obs.metrics.responses[NET_RESULT_DROPPED] == 1 &&
		  obs.metrics.responses[NET_RESULT_NONE] == 1);
	ASSERT_EQ(obs.metrics.device[0].requests == 1 && obs.metrics.device[1].requests == 2);
	ASSERT_EQ(obs.metrics.device[1].exceptions[EXC_ILLEGAL_DATA_ADDRESS], 1);
	ASSERT_EQ(obs.metrics.device[0].faults[FAULT_DELAY] == 1 && obs.metrics.device[1].faults[FAULT_DROP] == 1);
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
	ASSERT_EQ(net_obs_init(&obs, "rtu-udp", devs, 1, NULL, 0), 0);
	obs.ready = true;
	net_obs_request(&obs, NULL, devs[0], 7, 3, EXC_RESP, sizeof(EXC_RESP), NULL);
	len = net_obs_render_metrics(&obs, out, sizeof(out));
	ASSERT_EQ(len > 0 && len == strlen(out));
	ASSERT_EQ(strstr(out, "mogbus_info{version=\"") != NULL && strstr(out, "transport=\"rtu-udp\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nmogbus_ready 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nmogbus_requests_total{fc=\"3\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nmogbus_responses_total{result=\"exception\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "\nmogbus_device_exceptions_total{unit=\"7\",code=\"2\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "mogbus_device_info{unit=\"7\",name=\"Meter \\\"A\\\"\\\\1\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "mogbus_response_latency_seconds_bucket{le=\"+Inf\"} 1\n") != NULL);
	ASSERT_EQ(strstr(out, "# TYPE mogbus_response_latency_seconds histogram\n") != NULL);
	ASSERT_EQ(net_obs_render_metrics(&obs, tiny, sizeof(tiny)), 0);
	net_obs_close(&obs);
}

#ifndef _WIN32	/* the HTTP and control tests below drive real loopback sockets with POSIX calls */
/* True when the peer closed the connection: EOF, or a reset because the server closed with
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
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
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
		  strstr(resp, "\nmogbus_ready 1\n") != NULL);
	ASSERT_EQ(http_get(&obs, port, "HEAD /metrics HTTP/1.1\r\n\r\n", resp, sizeof(resp)));
	ASSERT_EQ(strstr(resp, "Content-Length: ") != NULL && strstr(resp, "mogbus_ready") == NULL);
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
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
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

	ASSERT_EQ(net_obs_init(&a, "tcp", NULL, 0, "127.0.0.1", port), 0);
	DEFER(obs_close, &a);
	ASSERT_EQ(net_obs_init(&b, "tcp", NULL, 0, "127.0.0.1", port), -1);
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
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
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
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	obs.control.enabled = true;

	/* The host plays the physical side: a raw PUT writes a point clients cannot. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/0", "{\"values\":[9]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(device_read(devs[0], SPACE_HOLDING, 0, 1, &value) && value == 9);
	ASSERT_EQ(!device_client_write(devs[0], SPACE_HOLDING, 0, 1, &value));
}

TEST(ObsControlReadsAndWritesDevices)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	devs[] = { make_control_device(arena) };
	static net_obs_t obs;
	u16		port = ts_free_port();
	static char	resp[NET_OBS_HTTP_OUT];

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	obs.control.enabled = true;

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
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/holding/10", "{\"values\":[1,2]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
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
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	obs.control.enabled  = true;
	obs.control.tcp_like = true;
	rng_seed(&rng, 1);

	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 1, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, 0);
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/exception", "{\"code\":6}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 2, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, 6);
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp),
		  "{\"faults\":[{\"kind\":\"exception\",\"percent\":100," "\"scheduled\":false,\"code\":6}]}");

	/* A later PUT replaces the kind; percent 0 never fires. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/exception", "{\"code\":4,\"percent\":0}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 3, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.exception_code, 0);

	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/exception", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200) && (devs[0]->faults.present & FAULT_BIT(FAULT_EXCEPTION)) == 0);
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/exception", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp), "{\"faults\":[]}");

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
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/exception", "{\"code\":9}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/exception", "{\"code\":12}", resp, sizeof(resp)));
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
	obs.control.tcp_like = false;
	obs.control.mbap     = true;
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/disconnect", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/corrupt", "{\"mode\":\"checksum\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
}

TEST(ObsControlManagesCustomFaults)
{
	arena_t*		arena = ARENA_ALLOC();
	device_t*		devs[] = { make_control_device(arena) };
	static net_obs_t	obs;
	u16			port = ts_free_port();
	static char		resp[NET_OBS_HTTP_OUT];
	rng_t			rng;
	static const u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };
	u8			out[260];
	fault_decision_t	decision;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	obs.control.enabled  = true;
	obs.control.tcp_like = true;
	rng_seed(&rng, 1);

	/* Set: the effect fires on the next request. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/flip",
			  "{\"function_codes\":[3,4],\"address_first\":0,\"address_last\":5,"
			  "\"effects\":\"set 0 77; delay-ms 200\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(devs[0]->custom_faults.count, 1);
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 1, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.custom_fired, 1);
	ASSERT_EQ(decision.delay_ms, 200);
	ASSERT_EQ(out[3], 77);

	/* List: built-in output unchanged, custom array appended. */
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults", "", resp, sizeof(resp)));
	ASSERT_EQ(body_of(resp),
		  "{\"faults\":[],\"custom\":[{\"name\":\"flip\",\"percent\":100,\"every\":0,\"fire\":0,"
		  "\"scheduled\":false,\"function_codes\":[3,4],\"address_first\":0,\"address_last\":5,"
		  "\"effects\":\"set 0 77; delay-ms 200\"}]}");

	/* Replace by name: the new trigger (every 2, fire 1) fires on the first of each two requests. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/flip",
			  "{\"every\":2,\"fire\":1,\"effects\":\"drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(devs[0]->custom_faults.count, 1);
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 2, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.drop, true);
	net_handle_pdu(&obs, NULL, devs[0], devs[0]->unit_id, &rng, 3, req, sizeof(req), out, &decision, NULL);
	ASSERT_EQ(decision.drop, false);

	/* Errors. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"nope\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"swap 1\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"drop; drop; drop; drop; drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"drop\",\"delay_ms\":5}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"drop\",\"address_first\":1}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"drop\",\"percent\":101}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"drop\",\"every\":2,\"percent\":50}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"exception 9\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/x", "{\"effects\":\"drop\",\"function_codes\":[200]}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/bad%20name", "{\"effects\":\"drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/drop", "{\"every\":2}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 400));
	ASSERT_EQ(control(&obs, port, "GET", "/api/devices/3/faults/custom/flip", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 405));
	ASSERT_EQ(devs[0]->custom_faults.count, 1);

	/* Capacity: four fit, a fifth is refused, a replacement still works. */
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/b", "{\"effects\":\"stale\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/c", "{\"effects\":\"drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/d", "{\"effects\":\"drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/e", "{\"effects\":\"drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 422));
	ASSERT_EQ(control(&obs, port, "PUT", "/api/devices/3/faults/custom/d", "{\"effects\":\"drop\"}", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));

	/* Clear. */
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/flip", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 200));
	ASSERT_EQ(control(&obs, port, "DELETE", "/api/devices/3/faults/custom/flip", "", resp, sizeof(resp)));
	ASSERT_EQ(status_is(resp, 404));
	ASSERT_EQ(devs[0]->custom_faults.count, 3);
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
	ASSERT_EQ(port != 0 && net_obs_init(&obs, "tcp", devs, 1, "127.0.0.1", port) == 0);
	DEFER(obs_close, &obs);
	obs.control.enabled = true;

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
	ASSERT_EQ(strstr(resp, "\nmogbus_control_requests_total{result=\"ok\"} 2\n") != NULL);
	ASSERT_EQ(strstr(resp, "\nmogbus_control_requests_total{result=\"error\"} 2\n") != NULL);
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
	if (g_conn.out_len < sizeof(g_conn.out))
		g_conn.out[g_conn.out_len] = '\0';	/* the buffer keeps older, longer responses */
	sscanf(g_conn.out, "HTTP/1.1 %d", &code);
	return code;
}

static void
guarded_obs(net_obs_t* obs, device_t** devs, const char* bind, const char* allowed, bool ui)
{
	net_obs_init(obs, "tcp", devs, 1, NULL, 0);
	obs->control.enabled = true;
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
	guarded_obs(&obs, devs, "0.0.0.0", "sim.lab,Mogbus", true);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: 10.1.2.3:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: [fd00::5]:9102\r\n\r\n"),
		  200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: SIM.lab:80\r\n\r\n"), 200);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices HTTP/1.1\r\nHost: mogbus\r\n\r\n"), 200);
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
	ASSERT_EQ((void*)strstr(g_conn.out, "\r\n\r\n"), g_conn.out + g_conn.out_len - 4);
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
			 "{\"points\":[{\"address\":0,\"registers\":1,\"type\":\"u16\",\"kind\":\"static\","
			 "\"read_only\":false,\"word_order\":\"high-first\",\"byte_order\":\"big\"},"
			 "{\"address\":10,\"registers\":2,\"type\":\"float32\"") != NULL);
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
	point_t		p = { .kind = POINT_STATIC, .space = SPACE_HOLDING, .type = VT_U16, .note = "Setpoint \"x\"" };
	u32		seen = 0;
	u32		from = 0;
	char		request[160];

	DEFER(ts_defer_arena_release, &arena);
	devs[0]->unit_id = 3;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);
	p.address = 1;
	p.note    = NULL;
	ASSERT_EQ(device_add_point(devs[0], &p), NULL);
	guarded_obs(&obs, devs, "127.0.0.1", "", false);
	ASSERT_EQ(feed_status(&obs, "GET /api/devices/3/points?space=holding HTTP/1.1\r\n\r\n"), 200);
	ASSERT_EQ(strstr(g_conn.out, "\"byte_order\":\"big\",\"note\":\"Setpoint \\\"x\\\"\"},{\"address\":1,") != NULL);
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
		"id=\"faults\"", "id=\"fname\"", "id=\"feffects\"", "id=\"actions\"", "id=\"actions_panel\"", "id=\"message\"", "id=\"views\"", "id=\"every\"", "id=\"plot\"", "id=\"plotview\"", "id=\"legend\"",
		"id=\"rate\"", "id=\"zoomin\"", "id=\"zoomout\"", "id=\"winlabel\"", "id=\"live\"", "id=\"pscroll\"", "id=\"measure\"", "id=\"padd\"", "id=\"padd_space\"", "id=\"padd_list\"", "id=\"padd_go\"", "id=\"graph\"", "id=\"overview_page\"", "id=\"device_page\"", "</html>",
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
