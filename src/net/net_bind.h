/**
 * @file
 * @brief Bind address resolution and TCP listening shared by the listeners and the datagram medium.
 */
#ifndef NET_BIND_H
#define NET_BIND_H

#include "os/os_socket.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/** @brief Most addresses a bind host name is tried with. */
enum
{
	NET_BIND_ADDR_MAX = 8,
};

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
