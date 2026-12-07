/**
 * @file
 * @brief WebAssembly sockets and os_wait() over a fixed in-instance virtual network.
 *
 * There is no OS socket in a browser. A socket is an index into one static table: a TCP pair
 * shares two byte rings (each end owns the ring it reads), a UDP socket owns a datagram queue.
 * Only IPv4 exists; host names resolve to 127.0.0.1. os_wait() cannot sleep, so while a caller
 * waits with a timeout it runs the host's idle callback (os_wasm.h), which steps the servers:
 * a blocking client call then gets its reply from a server of the same instance.
 */
#include "os/os_socket.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "os/os_wasm.h"
#include "vlib/macros.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

/** @brief Sizes of the virtual network. */
enum
{
	VNET_MAX_SOCKETS	= 128,
	VNET_RING		= 4096,		/**< bytes buffered per TCP direction */
	VNET_UDP_QUEUE		= 4,		/**< datagrams queued per UDP socket */
	VNET_MAX_DGRAM		= 1024,		/**< largest datagram kept (Modbus needs 260) */
	VNET_EPHEMERAL_FIRST	= 40000,
	VNET_EPHEMERAL_COUNT	= 20000,
	VNET_LOOPBACK		= 0x7f000001,
	VNET_NONE		= VNET_MAX_SOCKETS,	/**< "no socket" index */
};

typedef enum vnet_kind_t vnet_kind_t;
typedef struct vnet_addr_t vnet_addr_t;
typedef struct vnet_node_t vnet_node_t;

/** @brief What a table entry is. */
enum vnet_kind_t
{
	VNET_FREE,
	VNET_TCP_LISTEN,
	VNET_TCP_CONN,
	VNET_UDP,
};

/** @brief IPv4 address and port kept in os_addr_t.raw, host byte order. */
struct vnet_addr_t
{
	u32	ip;
	u16	port;
};

/** @brief One virtual socket. */
struct vnet_node_t
{
	vnet_kind_t	kind;
	vnet_addr_t	local;
	vnet_addr_t	remote;		/**< TCP peer, or the peer of a connected UDP socket */
	u32		peer;		/**< other TCP end, VNET_NONE before connect or after it closed */
	u32		listener;	/**< listener of a not yet accepted server end, else VNET_NONE */
	u32		seq;		/**< arrival order of a not yet accepted server end */
	bool		connected;	/**< TCP: paired once; UDP: os_connect() called */
	bool		peer_closed;
	u32		head;		/**< first used byte / datagram */
	u32		len;		/**< used bytes / datagrams */
	/** @brief The receive buffer: a byte ring for TCP, a datagram queue for UDP. */
	union
	{
		u8	ring[VNET_RING];
		/** @brief One queued datagram with its sender. */
		struct
		{
			vnet_addr_t	from;
			u32		len;
			u8		data[VNET_MAX_DGRAM];
		}	dgram[VNET_UDP_QUEUE];
	};
};

static vnet_node_t	vnet[VNET_MAX_SOCKETS];
static u32		vnet_next_port;
static u32		vnet_next_seq;
static os_wasm_idle_fn	vnet_idle;
static void*		vnet_idle_user;

_Static_assert(sizeof(vnet_addr_t) <= sizeof(((os_addr_t*)0)->raw), "os_addr_t too small");

/** @brief The live node of a handle, or NULL with errno = EBADF. */
static inline vnet_node_t*
node(os_socket_t s)
{
	if (s < 0 ||
	    s >= VNET_MAX_SOCKETS ||
	    vnet[s].kind == VNET_FREE)
	{
		errno = EBADF;
		return NULL;
	}
	return &vnet[s];
}

static inline vnet_addr_t
addr_get(const os_addr_t* addr)
{
	vnet_addr_t a = { 0 };

	if (addr->len == sizeof(a))
		memcpy(&a, addr->raw, sizeof(a));
	return a;
}

static inline void
addr_put(os_addr_t* addr, vnet_addr_t a)
{
	memset(addr, 0, sizeof(*addr));
	memcpy(addr->raw, &a, sizeof(a));
	addr->len = sizeof(a);
}

/** @brief True when a socket bound to `bound` receives what is sent to `to` (0.0.0.0 is any). */
static inline bool
bind_matches(vnet_addr_t bound, vnet_addr_t to)
{
	return bound.port == to.port &&
	       (bound.ip == to.ip || bound.ip == 0 || to.ip == 0);
}

/** @brief The socket of a kind bound to an address, or VNET_NONE. */
static inline u32
find_bound(vnet_kind_t kind, vnet_addr_t to)
{
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		if (vnet[i].kind == kind &&
		    bind_matches(vnet[i].local, to))
			return i;
	}
	return VNET_NONE;
}

static inline vnet_addr_t
ephemeral_of(vnet_kind_t kind)
{
	vnet_addr_t a = { .ip = VNET_LOOPBACK };

	do
		a.port = (u16)(VNET_EPHEMERAL_FIRST + vnet_next_port++ % VNET_EPHEMERAL_COUNT);
	while (find_bound(kind, a) != VNET_NONE);
	return a;
}

static inline vnet_addr_t
ephemeral(void)
{
	return ephemeral_of(VNET_UDP);
}

/** @brief A cleared table entry of a kind, or VNET_NONE with errno = EMFILE. */
static u32
node_alloc(vnet_kind_t kind)
{
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		if (vnet[i].kind != VNET_FREE)
			continue;
		memset(&vnet[i], 0, offsetof(vnet_node_t, head));
		vnet[i].kind     = kind;
		vnet[i].peer     = VNET_NONE;
		vnet[i].listener = VNET_NONE;
		vnet[i].head     = 0;
		vnet[i].len      = 0;
		return i;
	}
	errno = EMFILE;
	return VNET_NONE;
}

/** @brief Drops one TCP end; the peer reads what is buffered, then sees end of stream. */
static inline void
conn_close(u32 i)
{
	if (vnet[i].peer != VNET_NONE)
	{
		vnet[vnet[i].peer].peer        = VNET_NONE;
		vnet[vnet[i].peer].peer_closed = true;
	}
	vnet[i].kind = VNET_FREE;
}

/** @brief Copies into a ring in at most two pieces: bytes taken. */
static inline u32
ring_push(vnet_node_t* n, const u8* data, u32 len)
{
	u32 take = MIN(len, VNET_RING - n->len);
	u32 at   = (n->head + n->len) % VNET_RING;
	u32 one  = MIN(take, VNET_RING - at);

	memcpy(n->ring + at, data, one);
	memcpy(n->ring, data + one, take - one);
	n->len += take;
	return take;
}

static inline u32
ring_pop(vnet_node_t* n, u8* out, u32 cap)
{
	u32 take = MIN(cap, n->len);
	u32 one  = MIN(take, VNET_RING - n->head);

	memcpy(out, n->ring + n->head, one);
	memcpy(out + one, n->ring, take - one);
	n->head = (n->head + take) % VNET_RING;
	n->len -= take;
	return take;
}

/** @brief Queues a datagram on the UDP socket bound to `to`; dropped when none or full. */
static void
udp_deliver(vnet_addr_t from, vnet_addr_t to, const void* data, u32 len)
{
	u32		i = find_bound(VNET_UDP, to);
	vnet_node_t*	n;

	if (i == VNET_NONE ||
	    vnet[i].len == VNET_UDP_QUEUE)
		return;
	n = &vnet[i];
	n->dgram[(n->head + n->len) % VNET_UDP_QUEUE].from = from;
	n->dgram[(n->head + n->len) % VNET_UDP_QUEUE].len  = len;
	memcpy(n->dgram[(n->head + n->len) % VNET_UDP_QUEUE].data, data, MIN(len, VNET_MAX_DGRAM));
	n->len++;
}

/** @brief Pops a datagram: its real size (may exceed cap), or -1 with EAGAIN. */
static s64
udp_pop(vnet_node_t* n, void* out, u32 cap, os_addr_t* from)
{
	u32 len;

	if (n->len == 0)
	{
		errno = EAGAIN;
		return -1;
	}
	len = n->dgram[n->head].len;
	memcpy(out, n->dgram[n->head].data, MIN(cap, MIN(len, VNET_MAX_DGRAM)));
	if (from)
		addr_put(from, n->dgram[n->head].from);
	n->head = (n->head + 1) % VNET_UDP_QUEUE;
	n->len--;
	return len;
}

/** @brief Parses "a.b.c.d"; false when the text is not an IPv4 literal. */
static bool
parse_ipv4(const char* text, u32* out)
{
	u32	ip    = 0;
	u32	parts = 0;

	while (parts < 4)
	{
		u32 part   = 0;
		u32 digits = 0;

		for (; *text >= '0' && *text <= '9' && digits < 4; text++, digits++)
			part = part * 10 + (u32)(*text - '0');
		if (digits == 0 ||
		    part > 255)
			return false;
		ip = ip << 8 | part;
		parts++;
		if (parts < 4 &&
		    *text++ != '.')
			return false;
	}
	if (*text != '\0')
		return false;
	*out = ip;
	return true;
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
	vnet_addr_t a = { .port = port };

	if (!parse_ipv4(text, &a.ip))
		return false;
	addr_put(addr, a);
	return true;
}

u32
os_resolve(const char* host, u16 port, bool datagram, os_addr_t* out, u32 cap)
{
	vnet_addr_t a = { .ip = VNET_LOOPBACK, .port = port };

	(void)datagram;
	if (cap == 0 ||
	    (!parse_ipv4(host, &a.ip) && !os_host_name_valid(host)))
		return 0;
	addr_put(out, a);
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
	vnet_addr_t a = addr_get(addr);

	snprintf(out, size, "%u.%u.%u.%u:%u", a.ip >> 24, (a.ip >> 16) & 0xff, (a.ip >> 8) & 0xff,
		 a.ip & 0xff, a.port);
}

os_socket_t
os_tcp_listen(const os_addr_t* addr, int backlog)
{
	vnet_addr_t	a = addr_get(addr);
	u32		i;

	(void)backlog;
	if (a.port == 0)
		a.port = ephemeral_of(VNET_TCP_LISTEN).port;
	if (find_bound(VNET_TCP_LISTEN, a) != VNET_NONE)
	{
		errno = EADDRINUSE;
		return OS_SOCKET_INVALID;
	}
	i = node_alloc(VNET_TCP_LISTEN);
	if (i == VNET_NONE)
		return OS_SOCKET_INVALID;
	vnet[i].local = a;
	return (os_socket_t)i;
}

os_socket_t
os_tcp_accept(os_socket_t listener, os_addr_t* peer)
{
	u32 first = VNET_NONE;

	if (!node(listener))
		return OS_SOCKET_INVALID;
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
	{
		if (vnet[i].kind == VNET_TCP_CONN &&
		    vnet[i].listener == (u32)listener &&
		    (first == VNET_NONE || vnet[i].seq < vnet[first].seq))
			first = i;
	}
	if (first == VNET_NONE)
	{
		errno = EAGAIN;
		return OS_SOCKET_INVALID;
	}
	vnet[first].listener = VNET_NONE;
	if (peer)
		addr_put(peer, vnet[first].remote);
	return (os_socket_t)first;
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
	vnet_addr_t	a = addr_get(addr);
	u32		i;

	if (a.port == 0)
		a.port = ephemeral().port;
	if (find_bound(VNET_UDP, a) != VNET_NONE)
	{
		errno = EADDRINUSE;
		return OS_SOCKET_INVALID;
	}
	i = node_alloc(VNET_UDP);
	if (i == VNET_NONE)
		return OS_SOCKET_INVALID;
	vnet[i].local = a;
	return (os_socket_t)i;
}

u16
os_socket_port(os_socket_t s)
{
	const vnet_node_t* n = node(s);

	return n ? n->local.port : 0;
}

os_socket_t
os_socket_open(const os_addr_t* addr, bool datagram)
{
	u32 i = node_alloc(datagram ? VNET_UDP : VNET_TCP_CONN);

	(void)addr;
	if (i == VNET_NONE)
		return OS_SOCKET_INVALID;
	vnet[i].local = ephemeral();
	return (os_socket_t)i;
}

int
os_connect(os_socket_t s, const os_addr_t* addr)
{
	vnet_node_t*	c = node(s);
	vnet_addr_t	to;
	u32		li;
	u32		si;

	if (!c)
		return -1;
	to = addr_get(addr);
	c->remote = to;
	if (c->kind == VNET_UDP)
	{
		c->connected = true;
		return 0;
	}
	li = find_bound(VNET_TCP_LISTEN, to);
	if (li == VNET_NONE)
	{
		errno = ECONNREFUSED;
		return -1;
	}
	si = node_alloc(VNET_TCP_CONN);
	if (si == VNET_NONE)
		return -1;
	vnet[si].local     = vnet[li].local;
	vnet[si].remote    = c->local;
	vnet[si].peer      = (u32)s;
	vnet[si].listener  = li;
	vnet[si].seq       = vnet_next_seq++;
	vnet[si].connected = true;
	c->peer            = si;
	c->connected       = true;
	return 0;
}

int
os_connect_status(os_socket_t s)
{
	vnet_node_t* n = node(s);

	if (!n)
		return errno;
	return n->connected ? 0 : ENOTCONN;
}

s64
os_socket_recv(os_socket_t s, void* buf, u32 len)
{
	vnet_node_t* n = node(s);

	if (!n)
		return -1;
	switch (n->kind)
	{
	case VNET_UDP: { return udp_pop(n, buf, len, NULL); } break;
	case VNET_TCP_CONN:
	{
		if (n->len > 0)
			return ring_pop(n, buf, len);
		if (n->peer_closed)
			return 0;
		errno = n->connected ? EAGAIN : ENOTCONN;
	} break;
	default: { errno = ENOTSOCK; } break;
	}
	return -1;
}

s64
os_socket_send(os_socket_t s, const void* buf, u32 len)
{
	vnet_node_t* n = node(s);

	if (!n)
		return -1;
	switch (n->kind)
	{
	case VNET_UDP:
	{
		if (!n->connected)
		{
			errno = EDESTADDRREQ;
			return -1;
		}
		udp_deliver(n->local, n->remote, buf, len);
		return len;
	} break;
	case VNET_TCP_CONN:
	{
		if (n->peer == VNET_NONE)
			errno = n->peer_closed ? EPIPE : ENOTCONN;
		else if (vnet[n->peer].len == VNET_RING)
			errno = EAGAIN;
		else
			return ring_push(&vnet[n->peer], buf, len);
	} break;
	default: { errno = ENOTSOCK; } break;
	}
	return -1;
}

s64
os_udp_recv(os_socket_t s, void* buf, u32 cap, os_addr_t* peer)
{
	vnet_node_t* n = node(s);

	if (!n)
		return -1;
	if (n->kind != VNET_UDP)
	{
		errno = ENOTSOCK;
		return -1;
	}
	return udp_pop(n, buf, cap, peer);
}

s64
os_udp_send(os_socket_t s, const void* buf, u32 len, const os_addr_t* peer)
{
	vnet_node_t* n = node(s);

	if (!n)
		return -1;
	if (n->kind != VNET_UDP)
	{
		errno = ENOTSOCK;
		return -1;
	}
	udp_deliver(n->local, addr_get(peer), buf, len);
	return len;
}

void
os_socket_close(os_socket_t s)
{
	int		saved = errno;
	vnet_node_t*	n     = node(s);

	if (n)
	{
		switch (n->kind)
		{
		case VNET_TCP_CONN: { conn_close((u32)s); } break;
		case VNET_TCP_LISTEN:
		{
			for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
			{
				if (vnet[i].kind == VNET_TCP_CONN &&
				    vnet[i].listener == (u32)s)
					conn_close(i);
			}
			n->kind = VNET_FREE;
		} break;
		default: { n->kind = VNET_FREE; } break;
		}
	}
	errno = saved;
}

/** @brief What a socket reports now for the requested events. */
static short
revents(os_socket_t s, short events)
{
	vnet_node_t*	n = node(s);
	short		r = 0;

	if (!n)
		return OS_WAIT_INVAL;
	switch (n->kind)
	{
	case VNET_TCP_LISTEN:
	{
		for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
		{
			if (vnet[i].kind == VNET_TCP_CONN &&
			    vnet[i].listener == (u32)s)
				r = OS_WAIT_IN;
		}
	} break;
	case VNET_TCP_CONN:
	{
		if (n->len > 0 ||
		    n->peer_closed)
			r |= OS_WAIT_IN;
		if (n->peer_closed &&
		    n->len == 0)
			r |= OS_WAIT_HUP;
		if (n->peer_closed ||
		    (n->peer != VNET_NONE && vnet[n->peer].len < VNET_RING))
			r |= OS_WAIT_OUT;	/* a send to a closed peer reports EPIPE, as on POSIX */
	} break;
	case VNET_UDP:
	{
		r = n->len > 0 ? OS_WAIT_IN | OS_WAIT_OUT : OS_WAIT_OUT;
	} break;
	default: { } break;
	}
	return r & (short)(events | OS_WAIT_ERR | OS_WAIT_HUP | OS_WAIT_INVAL);
}

bool
os_wait_watchable(os_socket_t fd)
{
	(void)fd;
	return true;
}

int
os_wait(os_wait_entry_t* entries, u32 count, int timeout_ms)
{
	u64 deadline = timeout_ms < 0 ? UINT64_MAX : os_now_ms() + (u64)timeout_ms;

	for (;;)
	{
		int ready = 0;

		for (u32 i = 0; i < count; i++)
		{
			entries[i].revents = os_socket_valid(entries[i].fd) ?
					     revents(entries[i].fd, entries[i].events) : 0;
			ready += entries[i].revents != 0;
		}
		if (ready > 0 ||
		    timeout_ms == 0 ||
		    os_now_ms() >= deadline ||
		    !vnet_idle ||
		    !vnet_idle(vnet_idle_user))
			return ready;
	}
}

void
os_wasm_set_idle(os_wasm_idle_fn fn, void* user)
{
	vnet_idle      = fn;
	vnet_idle_user = user;
}

void
os_wasm_reset(void)
{
	for (u32 i = 0; i < VNET_MAX_SOCKETS; i++)
		vnet[i].kind = VNET_FREE;
	vnet_next_port = 0;
	vnet_next_seq  = 0;
}
