/* elk_poll_fds(): a host loop that waits with poll() on the reported
 * descriptors and then steps with a wait of 0 serves a client end to end. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "tests/tests_utils/test_support.h"
#include <poll.h>
#include <stdio.h>
#include <sys/socket.h>
#include <string.h>
#include <unistd.h>

enum
{
	TABLE_MAX = 64,
};

/* Host loop: ask what to wait on, poll() it, step without blocking. */
static void
host_wait_step(elk_t* ctx)
{
	elk_poll_fd_t	fds[TABLE_MAX];
	struct pollfd		p[TABLE_MAX];
	size_t			n = 0;
	int			timeout = -1;

	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT(timeout >= 0 && timeout <= 1000);
	for (size_t i = 0; i < n; i++)
		p[i] = (struct pollfd){ .fd = (int)fds[i].fd,
					.events = (short)(((fds[i].events & ELK_POLL_IN) ? POLLIN : 0) |
							  ((fds[i].events & ELK_POLL_OUT) ? POLLOUT : 0)) };
	(void)poll(p, (nfds_t)n, timeout > 200 ? 200 : timeout);
	(void)elk_step(ctx, 0);
}

static bool
ask(int fd, elk_t* ctx, uint16_t value)
{
	const u8	req[] = { 0, 1, 0, 0, 0, 6, 1, 3, 0, 0, 0, 1 };
	u8		rsp[11];

	if (!ts_send_socket(fd, req, sizeof(req)))
		return false;
	for (int i = 0; i < 50; i++)
	{
		struct pollfd p = { .fd = fd, .events = POLLIN };

		host_wait_step(ctx);
		if (poll(&p, 1, 0) > 0)
			break;
	}
	if (!ts_recv_exact(fd, rsp, sizeof(rsp), 1000))
		return false;
	return rsp[7] == 3 && rsp[9] == (value >> 8) && rsp[10] == (value & 0xFF);
}

static elk_t*
make(const char** endpoints, uint16_t* ports, int count)
{
	elk_t*		ctx = NULL;
	elk_point_t		pt = { .name = "pt", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 0x1234 };

	char			ids[4][8];
	const char*		bound[4];
	elk_endpoint_options_t	options[4] = { 0 };

	ASSERT(count >= 1 && count <= 4);
	for (int i = 0; i < count; i++)
	{
		snprintf(ids[i], sizeof(ids[i]), count == 1 ? "ep" : "ep-%d", i + 1);
		bound[i] = ids[i];
		ports[i] = ts_free_port();
		options[i].name = ids[i];
		options[i].port = ports[i];
	}
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &(elk_device_options_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) },
						     .points = &pt, .point_count = 1, .endpoints = bound, .endpoint_count = (uint32_t)count },
					     .device_count = 1, .endpoints = options, .endpoint_count = (uint32_t)count }, &ctx), ELK_OK);
	for (int i = 0; i < count; i++)
		endpoints[i] = ts_endpoint_id(ctx, ids[i]);
	return ctx;
}

TEST(PollFdsServerServesAClient)
{
	const char*	s[1];
	uint16_t		port[1];
	elk_t*		ctx = make(s, port, 1);
	elk_poll_fd_t	fds[TABLE_MAX];
	size_t			n = 0;
	int			timeout = -1;
	int			fd = -1;

	DEFER(ts_defer_destroy, &ctx);
	ASSERT(s[0] != NULL);
	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT_EQ(n, 1);
	ASSERT_EQ(fds[0].events, ELK_POLL_IN);
	ASSERT(timeout > 0 && timeout <= 1000);
	ASSERT_EQ(elk_poll_fds(ctx, NULL, 0, &n, &timeout), ELK_ERR_INVALID);
	ASSERT_EQ(n, 1);
	fd = ts_connect_loopback(port[0], AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT(ask(fd, ctx, 0x1234));
	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT_EQ(n, 2);	/* listener and the client connection */
}

TEST(PollFdsContextServesTwoServers)
{
	const char*	s[2];
	uint16_t		port[2];
	elk_t*		ctx = make(s, port, 2);
	elk_poll_fd_t	fds[TABLE_MAX];
	size_t			n = 0;
	int			timeout = -1;
	int			a;
	int			b;

	DEFER(ts_defer_destroy, &ctx);
	a = ts_connect_loopback(port[0], AF_INET, 1000);
	DEFER(ts_defer_close_fd, &a);
	b = ts_connect_loopback(port[1], AF_INET, 1000);
	DEFER(ts_defer_close_fd, &b);
	ASSERT(a >= 0 && b >= 0);
	ASSERT(ask(a, ctx, 0x1234));
	ASSERT(ask(b, ctx, 0x1234));
	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT_EQ(n, 4);
	ASSERT_EQ(elk_poll_fds(ctx, fds, 3, &n, &timeout), ELK_ERR_INVALID);
	ASSERT_EQ(n, 4);
}

TEST(PollFdsStopMeansStepNow)
{
	const char*	s[1];
	uint16_t		port[1];
	elk_t*		ctx = make(s, port, 1);
	elk_poll_fd_t	fds[TABLE_MAX];
	size_t			n = 0;
	int			timeout = -1;

	DEFER(ts_defer_destroy, &ctx);
	elk_stop(ctx);
	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT_EQ(timeout, 0);
	ASSERT_EQ(elk_step(ctx, 0), ELK_STOPPED);
	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT(n == 0 && timeout == 0);
	ASSERT_EQ(elk_poll_fds(NULL, fds, TABLE_MAX, &n, &timeout), ELK_ERR_INVALID);
}

/* A context with devices wakes its host loop every frame even when its endpoint is idle, as
 * elk_run() ticks them. */
TEST(PollFdsWithDevicesWakesEveryFrame)
{
	const char*	s[1];
	uint16_t	port[1];
	elk_t*		ctx = make(s, port, 1);
	elk_poll_fd_t	fds[TABLE_MAX];
	size_t		n = 0;
	int		timeout = -1;

	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_poll_fds(ctx, fds, TABLE_MAX, &n, &timeout), ELK_OK);
	ASSERT_EQ(n, 1);
	ASSERT_MSG(timeout > 0 && timeout <= 10, "timeout %d", timeout);
}
