#define _GNU_SOURCE
#include "tests/tests_utils/tls_proxy.h"
#include "tests/tests_utils/test_support.h"
#include "os/os_time.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#ifndef _WIN32
#include <fcntl.h>
#endif
#include <sys/socket.h>
#include <unistd.h>

static void
nonblocking(int fd)
{
#ifdef _WIN32
	u_long on = 1;

	(void)ioctlsocket((SOCKET)fd, FIONBIO, &on);
#else
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#endif
}

static bool
proxy_handshake(net_tls_conn_t* conn, int fd, tls_proxy_t* p)
{
	u64	deadline = os_now_ms() + 3000;

	while (!atomic_load(&p->stop) &&
	       os_now_ms() < deadline)
	{
		net_tls_status_t	st = net_tls_conn_handshake(conn);
		struct pollfd		pf = { .fd = fd, .events = POLLIN };

		if (st == NET_TLS_OK)
			return true;
		if (st != NET_TLS_WANT_READ &&
		    st != NET_TLS_WANT_WRITE)
			return false;
		if (st == NET_TLS_WANT_WRITE)
			pf.events = POLLOUT;
		poll(&pf, 1, 20);
	}
	return false;
}

static void
proxy_serve(tls_proxy_t* p, int fd)
{
	struct sockaddr_in	to = { .sin_family = AF_INET, .sin_port = htons(p->target),
				       .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	net_tls_conn_t*		conn;
	int			up = socket(AF_INET, SOCK_STREAM, 0);

	nonblocking(fd);
	conn = net_tls_conn_new(&p->tls, fd, 3000);
	if (!conn)
	{
		close(up);
		return;
	}
	if (proxy_handshake(conn, fd, p) &&
	    connect(up, (struct sockaddr*)&to, sizeof(to)) == 0)
	{
		nonblocking(up);
		while (!atomic_load(&p->stop))
		{
			char		buf[1024];
			int		n = 0;
			struct pollfd	pf[2] = { { .fd = fd, .events = POLLIN }, { .fd = up, .events = POLLIN } };
			net_tls_status_t st;

			poll(pf, 2, 20);
			st = net_tls_conn_read(conn, buf, sizeof(buf), &n);
			if (st == NET_TLS_EOF ||
			    st == NET_TLS_ERROR)
				break;
			if (st == NET_TLS_OK &&
			    n > 0)
				(void)ts_send_socket(up, (const u8*)buf, (u32)n);
			if (pf[1].revents & (POLLIN | POLLHUP | POLLERR))	/* Windows reports a close as POLLHUP alone */
			{
				ssize_t	got = recv(up, buf, sizeof(buf), 0);
				int	sent = 0;

				if (got <= 0)
					break;
				while (sent < got &&
				       !atomic_load(&p->stop))
				{
					int	w = 0;

					st = net_tls_conn_write(conn, buf + sent, (int)got - sent, &w);
					if (st == NET_TLS_OK)
						sent += w;
					else if (st != NET_TLS_WANT_READ &&
						 st != NET_TLS_WANT_WRITE)
						break;
					else
					{
						struct pollfd wait = { .fd = fd, .events = POLLIN | POLLOUT };

						poll(&wait, 1, 20);
					}
				}
			}
		}
	}
	net_tls_conn_close(conn);
	close(up);
}

static void*
proxy_thread(void* arg)
{
	tls_proxy_t*	p = arg;

	while (!atomic_load(&p->stop))
	{
		struct pollfd	pf = { .fd = p->fd, .events = POLLIN };
		int		fd;

		if (poll(&pf, 1, 50) <= 0)
			continue;
		fd = accept(p->fd, NULL, NULL);
		if (fd < 0)
			continue;
		proxy_serve(p, fd);
		close(fd);
	}
	return NULL;
}

bool
tls_proxy_start(tls_proxy_t* p, u16 target)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len = sizeof(addr);

	p->target = target;
	p->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (p->fd < 0 ||
	    bind(p->fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
	    listen(p->fd, 4) != 0 ||
	    getsockname(p->fd, (struct sockaddr*)&addr, &len) != 0 ||
	    !net_tls_ctx_init(&p->tls, &(net_tls_config_t){ .certificate = "tests/tls/server.pem",
							   .private_key = "tests/tls/server.key" }))
		return false;
	p->port = ntohs(addr.sin_port);
	return pthread_create(&p->thread, NULL, proxy_thread, p) == 0;
}

void
tls_proxy_stop(void* arg)
{
	tls_proxy_t*	p = arg;

	atomic_store(&p->stop, true);
	if (p->thread)
		pthread_join(p->thread, NULL);
	if (p->fd >= 0)
		close(p->fd);
	net_tls_ctx_close(&p->tls);
}
