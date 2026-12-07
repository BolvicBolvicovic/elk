/**
 * @file
 * @brief Bind address resolution and TCP listening shared by the listeners and the datagram medium.
 */
#ifndef NET_BIND_H
#define NET_BIND_H

#include "os/os_socket.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct net_bind_t net_bind_t;

/** @brief Most addresses a bind host name is tried with; the size of a kept bind address. */
enum
{
	NET_BIND_ADDR_MAX = 8,
	NET_BIND_HOST_MAX = 128,	/**< bind address text including the NUL */
};

/** @brief The address a medium bound, kept to bind it again after a restart fault. */
struct net_bind_t
{
	char	host[NET_BIND_HOST_MAX];
	u16	port;
};

/** @brief Remembers @p host (truncated to NET_BIND_HOST_MAX - 1 characters) and @p port. */
void	net_bind_remember(net_bind_t* bind, const char* host, u16 port);

/**
 * @brief Turns a bind address (an IPv4/IPv6 literal or a host name) plus port into the socket
 *        addresses to try, in order: a literal is itself, a name is resolved and its IPv4
 *        addresses come before its IPv6 ones.
 *
 * `out` holds NET_BIND_ADDR_MAX entries. Returns how many (0 after a WARN when the name does not resolve).
 */
u32	net_bind_addrs(const char* bind_address, u16 port, bool datagram, os_addr_t* out);

/**
 * @brief Opens, binds, and listens on a nonblocking TCP socket. bind_address is an IP literal
 *        or a host name (the first address that binds wins, see net_bind_addrs()).
 *
 * IPv6 sockets set IPV6_V6ONLY. Returns the socket or OS_SOCKET_INVALID.
 */
os_socket_t	net_tcp_listen(const char* bind_address, u16 port, int backlog);

#endif
