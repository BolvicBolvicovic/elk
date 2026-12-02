/**
 * @file
 * @brief Page-facing control of the WebAssembly virtual network.
 *
 * In the WebAssembly build there are no OS sockets: every server and client socket is an entry in
 * a fixed in-instance table, and bytes travel between two such entries. The page opens the other
 * end of a connection through this API, so a browser client can talk to a server built by the
 * library without leaving the wasm instance. All addresses are IPv4; host names resolve to
 * 127.0.0.1, because the sandbox has no DNS and no network outside the instance.
 */
#ifndef OS_NET_WASM_H
#define OS_NET_WASM_H

#include "os/os_socket.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/** @brief Opens a page-side TCP connection to a virtual listener, or OS_SOCKET_INVALID with the reason in os_last_error(). */
os_socket_t	wasm_net_connect(const char* host, u16 port);

/** @brief Reads from a page-side socket: bytes, 0 when the peer closed, -1 when nothing is buffered (os_would_block()). */
s64		wasm_net_recv(os_socket_t s, void* buf, u32 cap);

/** @brief Writes to a page-side socket: bytes written, or -1. */
s64		wasm_net_send(os_socket_t s, const void* buf, u32 len);

/** @brief True when a page-side socket can be read or closed without blocking. */
bool		wasm_net_readable(os_socket_t s);

/** @brief Closes a page-side socket. */
void		wasm_net_close(os_socket_t s);

/** @brief Opens a page-side UDP socket bound to host:port; port 0 picks an ephemeral port. */
os_socket_t	wasm_net_udp_open(const char* host, u16 port);

/** @brief Sends one datagram from a page-side UDP socket. */
s64		wasm_net_udp_send(os_socket_t s, const char* host, u16 port, const void* buf, u32 len);

/** @brief Receives one datagram and writes its sender as "ip:port": its real size, or -1 when none is queued. */
s64		wasm_net_udp_recv(os_socket_t s, void* buf, u32 cap, char* peer, u32 peer_cap);

/** @brief Readiness bits (OS_WAIT_*) of a virtual socket, as os_wait() would report them. */
short		wasm_net_revents(os_socket_t s, short events);

/** @brief Drops every virtual socket, for a page that resets its sandbox. */
void		wasm_net_reset(void);

#endif
