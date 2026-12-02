/**
 * @file
 * @brief WebAssembly sockets over a fixed in-instance virtual network.
 *
 * There is no OS socket in the browser. A socket here is an index into one static table; a TCP
 * pair shares a byte stream between two entries and a UDP entry owns a small datagram queue. The
 * page reaches the other side of a connection through os_net_wasm.h, so a browser client and a
 * library server (or client) exchange real Modbus ADUs entirely inside the wasm instance.
 */
#include "os/os_net_wasm.h"
#include "os/os_wait.h"
#include "vlib/macros.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

/** @brief Most virtual sockets one instance can hold (server connections, HTTP and page clients). */
enum
{
	VNET_MAX_SOCKETS	= 128,
	VNET_RING		= 4096,		/**< bytes buffered per TCP direction */
	VNET_UDP_QUEUE		= 8,		/**< datagrams queued per UDP socket */
	VNET_MAX_DGRAM		= 1024,		/**< largest queued datagram */
	VNET_EPHEMERAL_FIRST	= 40000,
	VNET_EPHEMERAL_LAST	= 60000,
};

typedef enum vnet_kind_t vnet_kind_t;
typedef struct vnet_addr_t vnet_addr_t;
typedef struct vnet_node_t vnet_node_t;
typedef struct vnet_dgram_t vnet_dgram_t;

/** @brief What a table entry is. */
enum vnet_kind_t
{
	VNET_FREE,
	VNET_TCP_LISTEN,
	VNET_TCP_CONN,
	VNET_UDP,
};

/** @brief IPv4 address and port stored inside os_addr_t.raw, in host byte order. */
struct vnet_addr_t
{
	u32	ip;
	u16	port;
	u16	family;
};

/** @brief One queued datagram with the sender's address. */
struct vnet_dgram_t
{
	vnet_addr_t	from;
	u32		len;
	u8		data[VNET_MAX_DGRAM];
};

/** @brief One virtual socket. */
struct vnet_node_t
{
	vnet_kind_t	kind;
	vnet_addr_t	local;
	u32		peer;		/**< index of the other TCP end, or VNET_MAX_SOCKETS */
	u32		listener;	/**< index of the listener for an unaccepted connection */
	bool		accepted;
	bool		closed;
	bool		peer_closed;
	bool		connected;	/**< UDP client called os_connect() */
	vnet_addr_t	remote;		/**< connected UDP peer */
	u32		rx_head;
	u32		rx_len;
	u8		rx[VNET_RING];
	u32		dq_head;
	u32		dq_len;
	vnet_dgram_t	dq[VNET_UDP_QUEUE];
};

static vnet_node_t	vnet_nodes[VNET_MAX_SOCKETS];
static u16		vnet_ephemeral = VNET_EPHEMERAL_FIRST;

_Static_assert(sizeof(vnet_addr_t) <= sizeof(((os_addr_t*)0)->raw), "os_addr_t too small");

/** @brief Table index of a handle, or VNET_MAX_SOCKETS when it is not a live socket. */
static u32
slot_of(os_socket_t s)
{
	if (s < 0 ||
	    (u32)s >= VNET_MAX_SOCKETS ||
	    vnet_nodes[s].kind == VNET_FREE)
	{
		errno = EBADF;
		return VNET_MAX_SOCKETS;
	}
	return (u32)s;
}

/** @brief Copies the address stored in an os_addr_t. */
static vnet_addr_t
addr_of(const os_addr_t* addr)
{
	vnet_addr_t a;

	memset(&a, 0, sizeof(a));
	if (addr &&
	    addr->len >= sizeof(a))
		memcpy(&a, addr->raw, sizeof(a));
	return a;
}

/** @brief Stores an address in an os_addr_t. */
static void
addr_set(os_addr_t* addr, vnet_addr_t a)
{
	memset(addr, 0, sizeof(*addr));
	memcpy(addr->raw, &a, sizeof(a));
	addr->len = sizeof(a);
}

/** @brief Parses "a.b.c.d"; false when the text is not an IPv4 literal. */
static bool
parse_ipv4(const char* text, u32* out)
{
	u32		ip   = 0;
	u32		part = 0;
	u32		seen = 0;
	const char*	p    = text;

	if (!text)
		return false;
	for (;;)
	{
		u32 digits = 0;

		while (*p >= '0' &&
		       *p <= '9')
		{
			part = part * 10 + (u32)(*p++ - '0');
			if (part > 255)
				return false;
			digits++;
		}
		if (digits == 0)
			return false;
		ip = (ip << 8) | part;
		if (*p == '\0')
			break;
		if (*p != '.' ||
		    seen == 3)
			return false;
		seen++;
		part = 0;
		p++;
	}
	if (seen != 3)
		return false;
	*out = ip;
	return true;
}

/** @brief Writes "a.b.c.d:port". */
static void
format_addr(vnet_addr_t a, char* out, u32 size)
{
	snprintf(out, size, "%u.%u.%u.%u:%u",
		 (a.ip >> 24) & 0xffu, (a.ip >> 16) & 0xffu,
		 (a.ip >> 8) & 0xffu, a.ip & 0xffu, a.port);
}

/** @brief True when a listener or UDP owner at a accepts a peer at b. */
static bool
same_bind(vnet_addr_t a, vnet_addr_t b)
{
	return a.port == b.port &&
	       (a.ip == b.ip || a.ip == 0 || b.ip == 0);
}

/** @brief Allocates a free table entry, or VNET_MAX_SOCKETS with errno set. */
static u32
node_alloc(vnet_kind_t kind)
{
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		vnet_node_t* n = &vnet_nodes[i];

		if (n->kind != VNET_FREE)
			continue;
		memset(n, 0, sizeof(*n));
		n->kind     = kind;
		n->peer     = VNET_MAX_SOCKETS;
		n->listener = VNET_MAX_SOCKETS;
		return i;
	}
	errno = EMFILE;
	return VNET_MAX_SOCKETS;
}

/** @brief A free ephemeral loopback port for a page or client socket. */
static u16
ephemeral_port(void)
{
	for (u32 tries = 0; tries < (u32)(VNET_EPHEMERAL_LAST - VNET_EPHEMERAL_FIRST); tries++)
	{
		u16		port = vnet_ephemeral;
		bool		used = false;
		vnet_addr_t	a    = { .ip = 0x7f000001u, .port = port };

		if (vnet_ephemeral++ >= VNET_EPHEMERAL_LAST)
			vnet_ephemeral = VNET_EPHEMERAL_FIRST;
		for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
		{
			if (vnet_nodes[i].kind != VNET_FREE &&
			    vnet_nodes[i].local.port == port &&
			    same_bind(vnet_nodes[i].local, a))
			{
				used = true;
				break;
			}
		}
		if (!used)
			return port;
	}
	return 0;
}

/** @brief Frees an entry after both ends are gone. */
static void
node_free(u32 slot)
{
	if (slot < VNET_MAX_SOCKETS)
		memset(&vnet_nodes[slot], 0, sizeof(vnet_nodes[slot]));
}

/** @brief Drops one TCP end; the peer sees a close after reading what is already buffered. */
static void
conn_close(u32 slot)
{
	vnet_node_t* n = &vnet_nodes[slot];
	u32	     peer = n->peer;

	if (peer < VNET_MAX_SOCKETS &&
	    vnet_nodes[peer].kind == VNET_TCP_CONN)
	{
		vnet_nodes[peer].peer_closed = true;
		vnet_nodes[peer].peer        = VNET_MAX_SOCKETS;
	}
	node_free(slot);
}

/** @brief Writes bytes into a node's receive ring: bytes written. */
static u32
ring_push(vnet_node_t* n, const u8* data, u32 len)
{
	u32 room = VNET_RING - n->rx_len;
	u32 take = MIN(len, room);

	for (u32 i = 0; i < take; i++)
		n->rx[(n->rx_head + n->rx_len + i) % VNET_RING] = data[i];
	n->rx_len += take;
	return take;
}

/** @brief Reads bytes from a node's receive ring: bytes read. */
static u32
ring_pop(vnet_node_t* n, u8* out, u32 cap)
{
	u32 take = MIN(cap, n->rx_len);

	for (u32 i = 0; i < take; i++)
		out[i] = n->rx[(n->rx_head + i) % VNET_RING];
	n->rx_head = (n->rx_head + take) % VNET_RING;
	n->rx_len -= take;
	return take;
}

/** @brief Queues a datagram on a UDP socket; false when the queue is full. */
static bool
dgram_push(vnet_node_t* n, vnet_addr_t from, const u8* data, u32 len)
{
	vnet_dgram_t* d;

	if (n->dq_len >= VNET_UDP_QUEUE)
		return false;
	d = &n->dq[(n->dq_head + n->dq_len) % VNET_UDP_QUEUE];
	d->from = from;
	d->len  = MIN(len, VNET_MAX_DGRAM);
	memcpy(d->data, data, d->len);
	n->dq_len++;
	return true;
}

/** @brief Pops one datagram: its real size, or -1 when the queue is empty. */
static s64
dgram_pop(vnet_node_t* n, u8* out, u32 cap, vnet_addr_t* from)
{
	vnet_dgram_t* d;

	if (n->dq_len == 0)
	{
		errno = EAGAIN;
		return -1;
	}
	d = &n->dq[n->dq_head];
	if (from)
		*from = d->from;
	memcpy(out, d->data, MIN(cap, d->len));
	n->dq_head = (n->dq_head + 1) % VNET_UDP_QUEUE;
	n->dq_len--;
	return (s64)d->len;
}

/** @brief Delivers one datagram to the UDP socket bound to ip:port. */
static void
udp_deliver(vnet_addr_t from, u32 ip, u16 port, const void* data, u32 len)
{
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		vnet_node_t* n = &vnet_nodes[i];

		if (n->kind != VNET_UDP)
			continue;
		if (n->local.port != port)
			continue;
		if (n->local.ip != 0 && n->local.ip != ip)
			continue;
		dgram_push(n, from, data, len);
		return;
	}
}

/** @brief Finds a TCP listener for ip:port. */
static u32
find_listener(u32 ip, u16 port)
{
	vnet_addr_t want = { .ip = ip, .port = port };

	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		if (vnet_nodes[i].kind == VNET_TCP_LISTEN &&
		    same_bind(vnet_nodes[i].local, want))
			return i;
	}
	return VNET_MAX_SOCKETS;
}

/** @brief Connects the client entry to a fresh server-side entry; -1 when nothing listens. */
static int
tcp_pair(u32 client)
{
	vnet_node_t* c = &vnet_nodes[client];
	u32	     li;
	u32	     si;

	li = find_listener(c->local.ip, c->local.port);
	if (li == VNET_MAX_SOCKETS)
	{
		errno = ECONNREFUSED;
		return -1;
	}
	si = node_alloc(VNET_TCP_CONN);
	if (si == VNET_MAX_SOCKETS)
		return -1;
	{
		vnet_node_t* s = &vnet_nodes[si];

		s->local    = vnet_nodes[li].local;
		s->peer     = client;
		s->listener = li;
		s->accepted = false;
	}
	c->kind      = VNET_TCP_CONN;
	c->peer      = si;
	c->listener  = VNET_MAX_SOCKETS;
	c->accepted  = true;
	return 0;
}

bool
os_ip_is_literal(const char* text)
{
	u32 ip;

	return parse_ipv4(text, &ip);
}

bool
os_addr_parse(os_addr_t* addr, const char* text, u16 port)
{
	vnet_addr_t a = { .ip = 0x7f000001u, .port = port, .family = 4 };

	if (!parse_ipv4(text, &a.ip))
		return false;
	addr_set(addr, a);
	return true;
}

u32
os_resolve(const char* host, u16 port, bool datagram, os_addr_t* out, u32 cap)
{
	vnet_addr_t a = { .ip = 0x7f000001u, .port = port, .family = 4 };

	(void)datagram;
	if (!host ||
	    !out ||
	    cap == 0)
		return 0;
	if (!parse_ipv4(host, &a.ip) &&
	    !os_host_name_valid(host))
		return 0;
	addr_set(&out[0], a);
	return 1;
}

bool
os_addr_is_ipv6(const os_addr_t* addr)
{
	(void)addr;
	return false;
}

void
os_addr_text(const os_addr_t* addr, char* out, u32 size)
{
	format_addr(addr_of(addr), out, size);
}

os_socket_t
os_tcp_listen(const os_addr_t* addr, int backlog)
{
	vnet_addr_t	a = addr_of(addr);
	u32		slot;

	(void)backlog;
	a.family = 4;
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		if (vnet_nodes[i].kind == VNET_TCP_LISTEN &&
		    same_bind(vnet_nodes[i].local, a))
		{
			errno = EADDRINUSE;
			return OS_SOCKET_INVALID;
		}
	}
	slot = node_alloc(VNET_TCP_LISTEN);
	if (slot == VNET_MAX_SOCKETS)
		return OS_SOCKET_INVALID;
	vnet_nodes[slot].local = a;
	return (os_socket_t)slot;
}

os_socket_t
os_tcp_accept(os_socket_t listener, os_addr_t* peer)
{
	u32 l = slot_of(listener);
	vnet_addr_t p = { .ip = 0x7f000001u, .family = 4 };

	if (l == VNET_MAX_SOCKETS ||
	    vnet_nodes[l].kind != VNET_TCP_LISTEN)
	{
		errno = EBADF;
		return OS_SOCKET_INVALID;
	}
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		vnet_node_t* n = &vnet_nodes[i];

		if (n->kind != VNET_TCP_CONN ||
		    n->accepted ||
		    n->listener != l)
			continue;
		n->accepted = true;
		n->listener = VNET_MAX_SOCKETS;
		if (n->peer < VNET_MAX_SOCKETS)
			p = vnet_nodes[n->peer].local;
		if (peer)
			addr_set(peer, p);
		return (os_socket_t)i;
	}
	errno = EAGAIN;
	return OS_SOCKET_INVALID;
}

bool
os_tcp_nodelay(os_socket_t s)
{
	(void)s;
	return true;
}

os_socket_t
os_udp_bind(const os_addr_t* addr)
{
	vnet_addr_t	a = addr_of(addr);
	u32		slot;

	a.family = 4;
	if (a.port == 0)
		a.port = ephemeral_port();
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		if (vnet_nodes[i].kind == VNET_UDP &&
		    same_bind(vnet_nodes[i].local, a))
		{
			errno = EADDRINUSE;
			return OS_SOCKET_INVALID;
		}
	}
	slot = node_alloc(VNET_UDP);
	if (slot == VNET_MAX_SOCKETS)
		return OS_SOCKET_INVALID;
	vnet_nodes[slot].local = a;
	return (os_socket_t)slot;
}

os_socket_t
os_socket_open(const os_addr_t* addr, bool datagram)
{
	vnet_addr_t	a = addr_of(addr);
	u32		slot;

	a.family = 4;
	if (datagram)
	{
		slot = node_alloc(VNET_UDP);
		if (slot == VNET_MAX_SOCKETS)
			return OS_SOCKET_INVALID;
		vnet_nodes[slot].local = (vnet_addr_t){
			.ip   = 0x7f000001u,
			.port = ephemeral_port(),
			.family = 4,
		};
		return (os_socket_t)slot;
	}
	a.port = ephemeral_port();
	slot = node_alloc(VNET_TCP_CONN);
	if (slot == VNET_MAX_SOCKETS)
		return OS_SOCKET_INVALID;
	vnet_nodes[slot].local  = a;
	vnet_nodes[slot].remote = addr_of(addr);
	return (os_socket_t)slot;
}

int
os_connect(os_socket_t s, const os_addr_t* addr)
{
	u32	     slot = slot_of(s);
	vnet_addr_t a    = addr_of(addr);

	if (slot == VNET_MAX_SOCKETS)
		return -1;
	if (vnet_nodes[slot].kind == VNET_UDP)
	{
		vnet_nodes[slot].remote    = a;
		vnet_nodes[slot].connected = true;
		return 0;
	}
	if (vnet_nodes[slot].kind != VNET_TCP_CONN)
	{
		errno = ENOTSOCK;
		return -1;
	}
	vnet_nodes[slot].local = a;
	if (tcp_pair(slot) < 0)
		return -1;
	vnet_nodes[slot].local = (vnet_addr_t){
		.ip     = 0x7f000001u,
		.port   = ephemeral_port(),
		.family = 4,
	};
	return 0;
}

int
os_connect_status(os_socket_t s)
{
	u32 slot = slot_of(s);

	if (slot == VNET_MAX_SOCKETS)
		return errno;
	if (vnet_nodes[slot].kind == VNET_UDP)
		return vnet_nodes[slot].connected ? 0 : ENOTCONN;
	if (vnet_nodes[slot].kind != VNET_TCP_CONN ||
	    vnet_nodes[slot].peer == VNET_MAX_SOCKETS)
		return ENOTCONN;
	return 0;
}

s64
os_socket_recv(os_socket_t s, void* buf, u32 len)
{
	u32 slot = slot_of(s);
	vnet_node_t* n;

	if (slot == VNET_MAX_SOCKETS)
		return -1;
	n = &vnet_nodes[slot];
	if (n->kind == VNET_UDP)
		return dgram_pop(n, buf, len, NULL);
	if (n->kind != VNET_TCP_CONN)
	{
		errno = ENOTSOCK;
		return -1;
	}
	if (n->rx_len > 0)
		return (s64)ring_pop(n, buf, len);
	if (n->peer_closed)
		return 0;
	errno = EAGAIN;
	return -1;
}

s64
os_socket_send(os_socket_t s, const void* buf, u32 len)
{
	u32 slot = slot_of(s);
	vnet_node_t* n;

	if (slot == VNET_MAX_SOCKETS)
		return -1;
	n = &vnet_nodes[slot];
	if (n->kind == VNET_UDP)
	{
		if (!n->connected)
		{
			errno = EDESTADDRREQ;
			return -1;
		}
		udp_deliver(n->local, n->remote.ip, n->remote.port, buf, len);
		return (s64)len;
	}
	if (n->kind != VNET_TCP_CONN)
	{
		errno = ENOTSOCK;
		return -1;
	}
	if (n->peer == VNET_MAX_SOCKETS)
	{
		errno = n->peer_closed ? EPIPE : ENOTCONN;
		return -1;
	}
	{
		vnet_node_t* p = &vnet_nodes[n->peer];
		u32	     put;

		if (p->rx_len >= VNET_RING)
		{
			errno = EAGAIN;
			return -1;
		}
		put = ring_push(p, buf, len);
		return (s64)put;
	}
}

s64
os_udp_recv(os_socket_t s, void* buf, u32 cap, os_addr_t* peer)
{
	u32	     slot = slot_of(s);
	vnet_addr_t from;
	s64	     got;

	if (slot == VNET_MAX_SOCKETS)
		return -1;
	if (vnet_nodes[slot].kind != VNET_UDP)
	{
		errno = ENOTSOCK;
		return -1;
	}
	got = dgram_pop(&vnet_nodes[slot], buf, cap, &from);
	if (got >= 0 &&
	    peer)
		addr_set(peer, from);
	return got;
}

s64
os_udp_send(os_socket_t s, const void* buf, u32 len, const os_addr_t* peer)
{
	u32	     slot = slot_of(s);
	vnet_addr_t a    = addr_of(peer);

	if (slot == VNET_MAX_SOCKETS)
		return -1;
	if (vnet_nodes[slot].kind != VNET_UDP)
	{
		errno = ENOTSOCK;
		return -1;
	}
	udp_deliver(vnet_nodes[slot].local, a.ip, a.port, buf, len);
	return (s64)len;
}

void
os_socket_close(os_socket_t s)
{
	int	saved = errno;
	u32	slot  = (s >= 0 && (u32)s < VNET_MAX_SOCKETS) ? (u32)s : VNET_MAX_SOCKETS;

	if (slot < VNET_MAX_SOCKETS &&
	    vnet_nodes[slot].kind != VNET_FREE)
	{
		if (vnet_nodes[slot].kind == VNET_TCP_CONN)
			conn_close(slot);
		else
		{
			if (vnet_nodes[slot].kind == VNET_TCP_LISTEN)
			{
				for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
				{
					if (vnet_nodes[i].kind == VNET_TCP_CONN &&
					    vnet_nodes[i].listener == slot)
						conn_close(i);
				}
			}
			node_free(slot);
		}
	}
	errno = saved;
}

/** @brief Names the ephemeral loopback address of a new page connector. */
static os_socket_t
page_tcp_connect(u32 ip, u16 port)
{
	u32 slot = node_alloc(VNET_TCP_CONN);

	if (slot == VNET_MAX_SOCKETS)
		return OS_SOCKET_INVALID;
	vnet_nodes[slot].local = (vnet_addr_t){
		.ip     = ip,
		.port   = port,
		.family = 4,
	};
	if (tcp_pair(slot) < 0)
	{
		node_free(slot);
		return OS_SOCKET_INVALID;
	}
	vnet_nodes[slot].local = (vnet_addr_t){
		.ip     = 0x7f000001u,
		.port   = ephemeral_port(),
		.family = 4,
	};
	return (os_socket_t)slot;
}

os_socket_t
wasm_net_connect(const char* host, u16 port)
{
	vnet_addr_t a = { .ip = 0x7f000001u, .port = port, .family = 4 };

	if (!parse_ipv4(host, &a.ip) &&
	    (!host || !os_host_name_valid(host)))
	{
		errno = EINVAL;
		return OS_SOCKET_INVALID;
	}
	return page_tcp_connect(a.ip, a.port);
}

s64
wasm_net_recv(os_socket_t s, void* buf, u32 cap)
{
	return os_socket_recv(s, buf, cap);
}

s64
wasm_net_send(os_socket_t s, const void* buf, u32 len)
{
	return os_socket_send(s, buf, len);
}

bool
wasm_net_readable(os_socket_t s)
{
	return (wasm_net_revents(s, OS_WAIT_IN) & (OS_WAIT_IN | OS_WAIT_HUP)) != 0;
}

void
wasm_net_close(os_socket_t s)
{
	os_socket_close(s);
}

os_socket_t
wasm_net_udp_open(const char* host, u16 port)
{
	os_addr_t addr;

	if (os_resolve(host ? host : "127.0.0.1", port, true, &addr, 1) != 1)
	{
		errno = EINVAL;
		return OS_SOCKET_INVALID;
	}
	return os_udp_bind(&addr);
}

s64
wasm_net_udp_send(os_socket_t s, const char* host, u16 port, const void* buf, u32 len)
{
	os_addr_t addr;

	if (!host ||
	    os_resolve(host, port, true, &addr, 1) != 1)
	{
		errno = EINVAL;
		return -1;
	}
	return os_udp_send(s, buf, len, &addr);
}

s64
wasm_net_udp_recv(os_socket_t s, void* buf, u32 cap, char* peer, u32 peer_cap)
{
	os_addr_t addr;
	s64	  got;

	if (peer &&
	    peer_cap)
		peer[0] = '\0';
	got = os_udp_recv(s, buf, cap, &addr);
	if (got >= 0 &&
	    peer &&
	    peer_cap)
	{
		char text[OS_ADDR_TEXT_SIZE];

		os_addr_text(&addr, text, sizeof(text));
		snprintf(peer, peer_cap, "%s", text);
	}
	return got;
}

short
wasm_net_revents(os_socket_t s, short events)
{
	u32		slot = (s >= 0 && (u32)s < VNET_MAX_SOCKETS) ? (u32)s : VNET_MAX_SOCKETS;
	vnet_node_t*	n;
	short		r = 0;

	if (slot == VNET_MAX_SOCKETS ||
	    vnet_nodes[slot].kind == VNET_FREE)
		return OS_WAIT_INVAL;
	n = &vnet_nodes[slot];
	switch (n->kind)
	{
		case VNET_TCP_LISTEN:
		{
			for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
			{
				if (vnet_nodes[i].kind == VNET_TCP_CONN &&
				    !vnet_nodes[i].accepted &&
				    vnet_nodes[i].listener == slot)
				{
					r |= OS_WAIT_IN;
					break;
				}
			}
			if (events & OS_WAIT_OUT)
				r |= OS_WAIT_OUT;
		} break;
		case VNET_TCP_CONN:
		{
			if (n->rx_len > 0 ||
			    n->peer_closed)
				r |= OS_WAIT_IN;
			if (n->peer_closed &&
			    n->rx_len == 0)
				r |= OS_WAIT_HUP;
			if (n->peer < VNET_MAX_SOCKETS &&
			    vnet_nodes[n->peer].rx_len < VNET_RING &&
			    (events & OS_WAIT_OUT))
				r |= OS_WAIT_OUT;
		} break;
		case VNET_UDP:
		{
			if (n->dq_len > 0)
				r |= OS_WAIT_IN;
			if (events & OS_WAIT_OUT)
				r |= OS_WAIT_OUT;
		} break;
		default: break;
	}
	return r;
}

void
wasm_net_reset(void)
{
	memset(vnet_nodes, 0, sizeof(vnet_nodes));
	vnet_ephemeral = VNET_EPHEMERAL_FIRST;
}
