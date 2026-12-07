/**
 * @file
 * @brief POSIX sockets and last-error classification.
 */
#define _GNU_SOURCE
#include "os/os_socket.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <fcntl.h>
#include <unistd.h>

#if !defined(SOCK_NONBLOCK) || !defined(SOCK_CLOEXEC) || !defined(MSG_NOSIGNAL)
#define OS_SOCK_FCNTL 1
#endif
#ifndef SOCK_NONBLOCK
#define SOCK_NONBLOCK 0
#endif
#ifndef SOCK_CLOEXEC
#define SOCK_CLOEXEC 0
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif

_Static_assert(sizeof(((os_addr_t*)0)->raw) >= sizeof(struct sockaddr_storage),
	       "os_addr_t too small");

static inline int
family_of(const os_addr_t* addr)
{
	return ((const struct sockaddr*)addr->raw)->sa_family;
}

/* Where SOCK_NONBLOCK/SOCK_CLOEXEC/MSG_NOSIGNAL are missing (macOS), set the same state with fcntl and SO_NOSIGPIPE. */
static inline int
prepare_socket(int s)
{
	if (s < 0)
		return s;
#ifdef OS_SOCK_FCNTL
	int	flags = fcntl(s, F_GETFL, 0);
	int	yes   = 1;

	if (flags < 0 ||
	    fcntl(s, F_SETFL, flags | O_NONBLOCK) < 0 ||
	    fcntl(s, F_SETFD, FD_CLOEXEC) < 0)
	{
		int saved = errno;

		close(s);
		errno = saved;
		return -1;
	}
#ifdef SO_NOSIGPIPE
	setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof(yes));
#else
	(void)yes;
#endif
#endif
	return s;
}

bool
os_ip_is_literal(const char* text)
{
	struct in_addr	addr4;
	struct in6_addr	addr6;

	if (!text)
		return false;
	return inet_pton(AF_INET, text, &addr4) == 1 ||
	       inet_pton(AF_INET6, text, &addr6) == 1;
}

bool
os_addr_parse(os_addr_t* addr, const char* text, u16 port)
{
	struct in_addr	addr4;
	struct in6_addr	addr6;

	memset(addr, 0, sizeof(*addr));
	if (inet_pton(AF_INET, text, &addr4) == 1)
	{
		struct sockaddr_in* a = (struct sockaddr_in*)addr->raw;

		a->sin_family = AF_INET;
		a->sin_port   = htons(port);
		a->sin_addr   = addr4;
		addr->len     = sizeof(*a);
		return true;
	}
	if (inet_pton(AF_INET6, text, &addr6) == 1)
	{
		struct sockaddr_in6* a = (struct sockaddr_in6*)addr->raw;

		a->sin6_family = AF_INET6;
		a->sin6_port   = htons(port);
		a->sin6_addr   = addr6;
		addr->len      = sizeof(*a);
		return true;
	}
	return false;
}

u32
os_resolve(const char* host, u16 port, bool datagram, os_addr_t* out, u32 cap)
{
	struct addrinfo	hints = { .ai_family   = AF_UNSPEC,
				  .ai_socktype = datagram ? SOCK_DGRAM : SOCK_STREAM,
				  .ai_flags    = AI_NUMERICSERV };
	struct addrinfo*	list = NULL;
	char			service[8];
	u32			n = 0;

	snprintf(service, sizeof(service), "%u", port);
	if (getaddrinfo(host, service, &hints, &list) != 0)
		return 0;
	for (const struct addrinfo* ai = list; ai && n < cap; ai = ai->ai_next)
	{
		if ((ai->ai_family != AF_INET && ai->ai_family != AF_INET6) ||
		    ai->ai_addrlen > sizeof(out[n].raw))
			continue;
		memset(&out[n], 0, sizeof(out[n]));
		memcpy(out[n].raw, ai->ai_addr, ai->ai_addrlen);
		out[n].len = (u32)ai->ai_addrlen;
		n++;
	}
	freeaddrinfo(list);
	return n;
}

bool
os_addr_is_ipv6(const os_addr_t* addr)
{
	return family_of(addr) == AF_INET6;
}

void
os_addr_text(const os_addr_t* addr, char* out, u32 size)
{
	char ip[INET6_ADDRSTRLEN];

	if (family_of(addr) == AF_INET6)
	{
		const struct sockaddr_in6* a = (const struct sockaddr_in6*)addr->raw;

		inet_ntop(AF_INET6, &a->sin6_addr, ip, sizeof(ip));
		snprintf(out, size, "[%s]:%u", ip, ntohs(a->sin6_port));
	}
	else
	{
		const struct sockaddr_in* a = (const struct sockaddr_in*)addr->raw;

		inet_ntop(AF_INET, &a->sin_addr, ip, sizeof(ip));
		snprintf(out, size, "%s:%u", ip, ntohs(a->sin_port));
	}
}

/* Failure paths close the socket without losing the error the caller reports. */
static inline os_socket_t
fail_close(int s)
{
	int saved = errno;

	close(s);
	errno = saved;
	return OS_SOCKET_INVALID;
}

os_socket_t
os_tcp_listen(const os_addr_t* addr, int backlog)
{
	int s   = prepare_socket(socket(family_of(addr), SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
	int yes = 1;

	if (s < 0)
		return OS_SOCKET_INVALID;
	setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
	if (family_of(addr) == AF_INET6)
		setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &yes, sizeof(yes));
	if (bind(s, (const struct sockaddr*)addr->raw, addr->len) < 0 ||
	    listen(s, backlog) < 0)
		return fail_close(s);
	return s;
}

os_socket_t
os_tcp_accept(os_socket_t listener, os_addr_t* peer)
{
	socklen_t	len = sizeof(peer->raw);
#ifdef OS_SOCK_FCNTL
	int		s   = prepare_socket(accept(listener, (struct sockaddr*)peer->raw, &len));
#else
	int		s   = accept4(listener, (struct sockaddr*)peer->raw, &len,
				      SOCK_NONBLOCK | SOCK_CLOEXEC);
#endif

	peer->len = len;
	return s < 0 ? OS_SOCKET_INVALID : s;
}

bool
os_tcp_nodelay(os_socket_t s)
{
	int yes = 1;

	return setsockopt(s, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes)) == 0;
}

os_socket_t
os_udp_bind(const os_addr_t* addr)
{
	int s   = prepare_socket(socket(family_of(addr), SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));
	int yes = 1;

	if (s < 0)
		return OS_SOCKET_INVALID;
	if (family_of(addr) == AF_INET6)
		setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, &yes, sizeof(yes));
	if (bind(s, (const struct sockaddr*)addr->raw, addr->len) < 0)
		return fail_close(s);
	return s;
}

u16
os_socket_port(os_socket_t s)
{
	struct sockaddr_storage	ss  = { 0 };
	socklen_t		len = sizeof(ss);

	if (getsockname(s, (struct sockaddr*)&ss, &len) != 0)
		return 0;
	if (ss.ss_family == AF_INET6)
		return ntohs(((const struct sockaddr_in6*)&ss)->sin6_port);
	return ss.ss_family == AF_INET ? ntohs(((const struct sockaddr_in*)&ss)->sin_port) : 0;
}

os_socket_t
os_socket_open(const os_addr_t* addr, bool datagram)
{
	int s = prepare_socket(socket(family_of(addr),
		       (datagram ? SOCK_DGRAM : SOCK_STREAM) | SOCK_NONBLOCK | SOCK_CLOEXEC, 0));

	return s < 0 ? OS_SOCKET_INVALID : s;
}

int
os_connect(os_socket_t s, const os_addr_t* addr)
{
	if (connect(s, (const struct sockaddr*)addr->raw, addr->len) == 0)
		return 0;
	return errno == EINPROGRESS ? 1 : -1;
}

int
os_connect_status(os_socket_t s)
{
	int		err = 0;
	socklen_t	len = sizeof(err);

	if (getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &len) < 0)
		return errno;
	return err;
}

s64
os_socket_recv(os_socket_t s, void* buf, u32 len)
{
	return recv(s, buf, len, 0);
}

s64
os_socket_send(os_socket_t s, const void* buf, u32 len)
{
	return send(s, buf, len, MSG_NOSIGNAL);
}

s64
os_udp_recv(os_socket_t s, void* buf, u32 cap, os_addr_t* peer)
{
	socklen_t	len = sizeof(peer->raw);
	/* MSG_TRUNC makes the return value the real datagram size even when it did not fit. */
	ssize_t		got = recvfrom(s, buf, cap, MSG_TRUNC, (struct sockaddr*)peer->raw, &len);

	peer->len = len;
	return got;
}

s64
os_udp_send(os_socket_t s, const void* buf, u32 len, const os_addr_t* peer)
{
	return sendto(s, buf, len, MSG_NOSIGNAL, (const struct sockaddr*)peer->raw, peer->len);
}

void
os_socket_close(os_socket_t s)
{
	int saved = errno;

	close(s);
	errno = saved;
}
