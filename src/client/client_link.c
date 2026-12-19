/**
 * @file
 * @brief Client link: connect (resolve, TCP/UDP socket, TLS handshake, serial open) and byte I/O.
 */
#include "client/client_link.h"
#include "os/os_error.h"
#include "os/os_time.h"
#include "util/log.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static void
link_fail(client_link_t* l, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

static void
link_fail(client_link_t* l, const char* fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(l->error, sizeof(l->error), fmt, ap);
	va_end(ap);
}

static inline bool
is_serial(const client_link_t* l)
{
	return l->kind == ELK_LINK_SERIAL;
}

static inline bool
is_datagram(const client_link_t* l)
{
	return l->kind == ELK_LINK_UDP;
}

elk_result_t
client_link_init(client_link_t* l, const elk_link_options_t* options, u16 port)
{
	const char*	host = NULL;
	const char*	tls_server_name = NULL;
	const elk_tls_options_t* tls = NULL;

	*l = (client_link_t){ .kind = options->kind, .sock = OS_SOCKET_INVALID, .ser = OS_SERIAL_INVALID,
			      .slave = OS_SERIAL_INVALID };
	switch (options->kind)
	{
	case ELK_LINK_TCP:
	{
		host = options->tcp.address;
		tls  = &options->tcp.tls;
	} break;
	case ELK_LINK_UDP: { host = options->udp.address; } break;
	case ELK_LINK_SERIAL:
	{
		l->baud      = options->serial.baud;
		l->data_bits = options->serial.data_bits ? options->serial.data_bits : 8;
		l->parity    = options->serial.parity;
		l->stop_bits = options->serial.stop_bits ? options->serial.stop_bits : 1;
		l->rs485     = rs485_from_public(&options->serial.rs485);
	} break;
	default:
	{
		link_fail(l, "a client link is tcp, udp or serial");
		return ELK_ERR_INVALID;
	} break;
	}

	if (is_serial(l))
	{
		const char*	path = options->serial.path;

		if (!os_rs485_valid(&l->rs485))
		{
			link_fail(l, "invalid RS-485 settings (rs485 off, kernel or rts, RTS delays 0 to 100000 us, set_rts only with rts)");
			return ELK_ERR_INVALID;
		}
		if (!path ||
		    path[0] == '\0' ||
		    strlen(path) >= sizeof(l->path))
		{
			link_fail(l, "serial modes need a device path of 1 to %zu characters", sizeof(l->path) - 1);
			return ELK_ERR_INVALID;
		}
		if (!os_serial_supported())
		{
			link_fail(l, "serial lines are not supported on this platform");
			return ELK_ERR_UNSUPPORTED;
		}
		if ((l->data_bits != 7 && l->data_bits != 8) ||
		    (l->stop_bits != 1 && l->stop_bits != 2) ||
		    l->parity > ELK_PARITY_SPACE ||
		    (l->baud != 0 && !os_baud_is_standard(l->baud)))
		{
			link_fail(l, "invalid serial line settings (8 data bits for RTU, 7 or 8 "
				  "for ASCII, 1 or 2 stop bits, a standard baud rate)");
			return ELK_ERR_INVALID;
		}
		snprintf(l->path, sizeof(l->path), "%s", path);
		return ELK_OK;
	}

	if (!host)
		host = "127.0.0.1";
	l->port    = port;
	l->literal = strlen(host) < sizeof(l->host) && os_addr_parse(&l->addrs[0], host, l->port);
	if (strlen(host) >= sizeof(l->host) ||
	    (!l->literal && !os_host_name_valid(host)))
	{
		link_fail(l, "host '%s' is not an IP address or a host name", host);
		return ELK_ERR_INVALID;
	}
	l->addr_count = l->literal ? 1 : 0;
	snprintf(l->host, sizeof(l->host), "%s", host);
	if (tls &&
	    tls->enabled)
	{
		net_tls_client_config_t	config = { .ca_certificate = tls->ca_certificate,
						   .certificate    = tls->certificate,
						   .private_key    = tls->private_key,
						   .verify         = !tls->insecure };

		tls_server_name = tls->server_name ? tls->server_name : host;
		if (strlen(tls_server_name) >= sizeof(l->tls_name))
		{
			link_fail(l, "TLS server name is longer than %zu characters", sizeof(l->tls_name) - 1);
			return ELK_ERR_INVALID;
		}
		snprintf(l->tls_name, sizeof(l->tls_name), "%s", tls_server_name);
		if (!net_tls_client_ctx_init(&l->tls_ctx, &config))
		{
			link_fail(l, "TLS: %s", l->tls_ctx.error);
			return ELK_ERR_INVALID;
		}
		l->tls_enabled = true;
	}
	return ELK_OK;
}

void
client_link_close(client_link_t* l)
{
	if (l->tls)
		net_tls_conn_close(l->tls);
	l->tls = NULL;
	if (os_socket_valid(l->sock))
		os_socket_close(l->sock);
	if (l->ser != OS_SERIAL_INVALID)
	{
		serial_rts_abort(&l->rts);
		os_serial_close(l->ser);
	}
	if (l->slave != OS_SERIAL_INVALID)
		os_serial_close(l->slave);
	l->sock  = OS_SOCKET_INVALID;
	l->ser   = OS_SERIAL_INVALID;
	l->slave = OS_SERIAL_INVALID;
	l->phase = CLIENT_LINK_IDLE;
}

void
client_link_release(client_link_t* l)
{
	client_link_close(l);
	net_tls_ctx_close(&l->tls_ctx);
}

bool
client_link_up(const client_link_t* l)
{
	return l->phase == CLIENT_LINK_UP;
}

bool
client_link_is_stream(const client_link_t* l)
{
	return !is_datagram(l) && !is_serial(l);
}

void
client_link_begin(client_link_t* l)
{
	l->phase = CLIENT_LINK_RESOLVE;
}

void
client_link_cancel(client_link_t* l)
{
	/* A half-sent or unanswered stream request must not be followed by another on the same
	 * connection. */
	if (client_link_is_stream(l))
		client_link_close(l);
	serial_rts_abort(&l->rts);
}

static inline bool
past(u64 deadline)
{
	return os_now_ms() >= deadline;
}

/* Gives up on the address being tried: the next one, or the failure when none is left. */
static inline client_link_status_t
next_addr(client_link_t* l)
{
	client_link_close(l);
	if (++l->addr_index < l->addr_count)
	{
		l->phase = CLIENT_LINK_OPEN;
		return CLIENT_LINK_PENDING;
	}
	return CLIENT_LINK_FAILED;
}

/* One transition of the way up: PENDING while it goes on (l->phase says where). */
static client_link_status_t
step_once(client_link_t* l, u64 deadline_ms)
{
	switch (l->phase)
	{
	case CLIENT_LINK_RESOLVE:
	{
		if (is_serial(l))
		{
			l->ser = os_serial_open(false, "client", l->path, l->baud, l->data_bits,
						(parity_t)l->parity, l->stop_bits, &l->slave, NULL, 0);
			if (l->ser == OS_SERIAL_INVALID)
			{
				link_fail(l, "cannot open serial device '%s'", l->path);
				return CLIENT_LINK_FAILED;
			}
			if (l->rs485.mode != RS485_OFF)
			{
				bool manual = l->rs485.mode == RS485_RTS;

				if (!(manual ? serial_rts_open(l->ser, &l->rs485) :
					       os_serial_rs485(l->ser, &l->rs485)))
				{
					link_fail(l, "RS-485 %s refused by %s: %s", manual ? "RTS control" : "mode",
						  l->path, os_last_error_text());
					os_serial_close(l->ser);
					l->ser = OS_SERIAL_INVALID;
					return CLIENT_LINK_FAILED;
				}
			}
			serial_rts_init(&l->rts, l->ser, &l->rs485,
					l->baud ? l->baud : os_serial_baud(l->ser),
					serial_char_bits(l->data_bits, (parity_t)l->parity, l->stop_bits));
			l->phase = CLIENT_LINK_UP;
			return CLIENT_LINK_CONNECTED;
		}
		/* A name is resolved on every connect, so a changed address is picked up. This
		 * blocks for as long as the resolver takes. */
		if (!l->literal)
		{
			l->addr_count = os_resolve(l->host, l->port, is_datagram(l), l->addrs,
						   CLIENT_LINK_ADDR_MAX);
			if (l->addr_count == 0)
			{
				link_fail(l, "cannot resolve host '%s'", l->host);
				return CLIENT_LINK_FAILED;
			}
		}
		l->addr_index = 0;
		l->phase      = CLIENT_LINK_OPEN;
		return CLIENT_LINK_PENDING;
	} break;
	case CLIENT_LINK_OPEN:
	{
		/* Each address gets an equal share of what is left. */
		u64 now  = os_now_ms();
		u64 left = deadline_ms > now ? deadline_ms - now : 0;
		int rc;

		l->conn_deadline = now + left / (l->addr_count - l->addr_index);
		l->sock = os_socket_open(&l->addrs[l->addr_index], is_datagram(l));
		if (!os_socket_valid(l->sock))
		{
			link_fail(l, "socket: %s", os_last_error_text());
			return next_addr(l);
		}
		rc = os_connect(l->sock, &l->addrs[l->addr_index]);
		if (rc < 0)
		{
			link_fail(l, "connect %s:%u: %s", l->host, l->port, os_error_text(os_last_error()));
			return next_addr(l);
		}
		l->phase = CLIENT_LINK_CONNECTING;
		return CLIENT_LINK_PENDING;
	} break;
	case CLIENT_LINK_CONNECTING:
	{
		os_wait_entry_t	pfd = { .fd = l->sock, .events = OS_WAIT_OUT };
		int		so_error;

		if (os_wait(&pfd, 1, 0) <= 0)
		{
			if (!past(l->conn_deadline))
				return CLIENT_LINK_PENDING;
			link_fail(l, "connect %s:%u: timed out", l->host, l->port);
			return next_addr(l);
		}
		so_error = os_connect_status(l->sock);
		if (so_error != 0)
		{
			link_fail(l, "connect %s:%u: %s", l->host, l->port, os_error_text(so_error));
			return next_addr(l);
		}
		if (!is_datagram(l))
			(void)os_tcp_nodelay(l->sock);
		if (!l->tls_enabled)
		{
			l->phase = CLIENT_LINK_UP;
			return CLIENT_LINK_CONNECTED;
		}
		l->tls = net_tls_client_conn_new(&l->tls_ctx, l->sock, l->tls_name);
		if (!l->tls)
		{
			link_fail(l, "TLS: %s", l->tls_ctx.error);
			client_link_close(l);
			return CLIENT_LINK_FAILED;
		}
		l->phase = CLIENT_LINK_HANDSHAKE;
		return CLIENT_LINK_PENDING;
	} break;
	case CLIENT_LINK_HANDSHAKE:
	{
		net_tls_status_t hs = net_tls_conn_handshake(l->tls);

		switch (hs)
		{
		case NET_TLS_OK:
		{
			l->phase = CLIENT_LINK_UP;
			return CLIENT_LINK_CONNECTED;
		} break;
		case NET_TLS_WANT_READ:
		case NET_TLS_WANT_WRITE:
		{
			if (!past(deadline_ms))
				return CLIENT_LINK_PENDING;
			link_fail(l, "TLS handshake with %s:%u timed out", l->host, l->port);
		} break;
		default:
		{
			link_fail(l, "TLS handshake with %s:%u failed: %s", l->host, l->port,
				  hs == NET_TLS_EOF ? "the server closed the connection" : l->tls->error);
		} break;
		}
		client_link_close(l);
		return CLIENT_LINK_FAILED;
	} break;
	case CLIENT_LINK_UP: { return CLIENT_LINK_CONNECTED; } break;
	default: { INVALID_CODE_PATH; } break;	/* IDLE: client_link_begin() was not called */
	}
}

client_link_status_t
client_link_step(client_link_t* l, u64 deadline_ms)
{
	for (;;)
	{
		u8			before = l->phase;
		client_link_status_t	st     = step_once(l, deadline_ms);

		/* Moved on: keep going until something has to be waited for. */
		if (st == CLIENT_LINK_PENDING &&
		    l->phase != before)
			continue;
		return st;
	}
}

s64
client_link_read(client_link_t* l, void* buf, u32 len)
{
	if (l->tls)
	{
		int			got = 0;
		net_tls_status_t	st  = net_tls_conn_read(l->tls, buf, (int)len, &got);

		l->tls_retry = st == NET_TLS_WANT_READ || st == NET_TLS_WANT_WRITE;
		return st == NET_TLS_OK ? got : st == NET_TLS_EOF ? 0 : -1;
	}
	return is_serial(l) ? os_serial_read(l->ser, buf, len) : os_socket_recv(l->sock, buf, len);
}

s64
client_link_write(client_link_t* l, const void* buf, u32 len)
{
	if (l->tls)
	{
		int			put = 0;
		net_tls_status_t	st  = net_tls_conn_write(l->tls, buf, (int)len, &put);

		l->tls_retry = st == NET_TLS_WANT_READ || st == NET_TLS_WANT_WRITE;
		return st == NET_TLS_OK ? put : -1;
	}
	return is_serial(l) ? os_serial_write(l->ser, buf, len) : os_socket_send(l->sock, buf, len);
}

bool
client_link_would_block(const client_link_t* l)
{
	return l->tls ? l->tls_retry : os_retry();
}

const char*
client_link_error_text(const client_link_t* l)
{
	return l->tls ? l->tls->error : os_last_error_text();
}

u32
client_link_events(const client_link_t* l, u32 fallback)
{
	u32 events = l->tls ? net_tls_conn_poll_events(l->tls) : 0;

	return events ? events : fallback;
}

os_socket_t
client_link_fd(const client_link_t* l)
{
	return os_socket_valid(l->sock) ? l->sock : (os_socket_t)l->ser;
}

void
client_link_wait(const client_link_t* l, bool sending, os_wait_entry_t* entry, u64* deadline_ms)
{
	u32 events;

	switch (l->phase)
	{
	case CLIENT_LINK_CONNECTING:
	{
		*entry       = (os_wait_entry_t){ .fd = l->sock, .events = OS_WAIT_OUT };
		*deadline_ms = l->conn_deadline;
		return;
	} break;
	case CLIENT_LINK_HANDSHAKE: { events = net_tls_conn_poll_events(l->tls); } break;
	case CLIENT_LINK_UP:
	{
		if (sending)
		{
			int turnaround = serial_rts_poll_ms(&l->rts);

			if (turnaround >= 0)
			{
				/* RTS is up: no descriptor to wait for, only the deadline of the turnaround. */
				*entry       = (os_wait_entry_t){ .fd = OS_SOCKET_INVALID };
				*deadline_ms = turnaround ? os_now_ms() + (u64)turnaround : 0;
				return;
			}
		}
		events = client_link_events(l, sending ? OS_WAIT_OUT : OS_WAIT_IN);
	} break;
	default:	/* nothing to wait for: step again */
	{
		*entry       = (os_wait_entry_t){ .fd = OS_SOCKET_INVALID };
		*deadline_ms = 0;
		return;
	} break;
	}
	*entry = (os_wait_entry_t){ .fd = client_link_fd(l), .events = (short)events };
}
