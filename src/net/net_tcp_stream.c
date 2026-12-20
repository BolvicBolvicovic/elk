/**
 * @file
 * @brief Generic TCP stream medium over net_tcp_pool, driving a net_proto_t adapter.
 */
#define _GNU_SOURCE
#include "util/step.h"
#include "net/net_tcp_stream.h"
#include "elk.h"
#include "net/net_link.h"
#include "net/net_obs.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <stddef.h>
#include <string.h>

/* The pool hands out its part of a slot (net_stream_conn_t.base); NULL stays NULL (the listener). */
static inline net_stream_conn_t*
stream_conn(net_tcp_conn_t* base)
{
	return base ? (net_stream_conn_t*)((u8*)base - offsetof(net_stream_conn_t, base)) : NULL;
}

static inline void
conn_close(net_stream_t* stream, net_stream_conn_t* conn, net_close_reason_t reason)
{
	net_tcp_pool_close_conn(&stream->pool, &conn->base, reason);
}

/* Closes a connection whose adapter asked for it (disconnect fault); true when it is closed. */
static bool
conn_check_close_request(net_stream_t* stream, net_stream_conn_t* conn)
{
	if (!os_socket_valid(conn->base.fd) ||
	    !stream->proto->close_requested(stream->actx, &conn->head))
		return false;
	conn_close(stream, conn, stream->proto->close_reason
				 ? stream->proto->close_reason(stream->actx, &conn->head)
				 : NET_CLOSE_DISCONNECT_FAULT);
	return true;
}

static inline bool
tls_active(const net_stream_t* stream)
{
	return stream->tls_ctx && stream->tls_ctx->ssl_ctx;
}

/* Decrypted bytes may sit inside OpenSSL while the socket has nothing to read. Only while the
 * adapter is not busy, so a delayed reply or an upstream request is never overtaken. */
static inline bool
conn_tls_buffered(const net_stream_t* stream, net_stream_conn_t* conn)
{
	return conn->tls &&
	       conn->tls->handshake_done &&
	       !stream->proto->busy(stream->actx, &conn->head) &&
	       net_tls_conn_pending(conn->tls) > 0;
}

static bool
conn_tls_handshake(net_stream_t* stream, net_stream_conn_t* conn)
{
	char			subject[512];
	net_tls_status_t	status = net_tls_conn_handshake(conn->tls);

	switch (status)
	{
	case NET_TLS_OK:
	{
		conn->base.last_activity_ms = os_now_ms();
		LOG_DEBUG("TLS handshake complete with %s", conn->base.peer);
		if (net_tls_conn_peer_subject(conn->tls, subject, sizeof(subject)))
			LOG_INFO("client %s authenticated TLS peer subject: %s", conn->base.peer, subject);
		return true;
	} break;
	case NET_TLS_WANT_READ:
	case NET_TLS_WANT_WRITE: { return true; } break;
	case NET_TLS_ERROR:
	{
		LOG_WARN("client %s TLS handshake failed: %s", conn->base.peer, conn->tls->error);
	} break;
	case NET_TLS_EOF: { } break;
	default: { INVALID_CODE_PATH; } break;
	}
	conn_close(stream, conn, NET_CLOSE_TLS);
	return false;
}

/* A TLS handshake has its own deadline from accept, even with the idle timeout disabled. */
static void
close_stalled_handshakes(net_stream_t* stream, u64 now_ms)
{
	u32 timeout_ms = stream->tls_handshake_timeout_ms;

	if (!tls_active(stream) ||
	    timeout_ms == 0)
		return;
	for (u32 i = 0; i < stream->pool.conn_count; i++)
	{
		net_stream_conn_t* conn = stream_conn((net_tcp_conn_t*)((u8*)stream->pool.conns +
								  (size_t)i * stream->pool.conn_size));

		if (!os_socket_valid(conn->base.fd) ||
		    !conn->tls ||
		    conn->tls->handshake_done ||
		    conn->tls->handshake_deadline_ms == 0 ||
		    now_ms < conn->tls->handshake_deadline_ms)
			continue;
		LOG_WARN("client %s TLS handshake exceeded %u ms, closing", conn->base.peer, timeout_ms);
		conn_close(stream, conn, NET_CLOSE_TLS);
	}
}

static void
pool_on_accept(void* ctx, net_tcp_conn_t* base, u64 now_ms)
{
	net_stream_t* stream = ctx;

	net_stream_conn_t* conn = stream_conn(base);

	conn->tls = NULL;
	net_link_conn_reset(&conn->head);
	conn->head.state       = stream->states + (size_t)(conn - stream->slots) * stream->state_size;
	conn->head.peer        = base->peer;
	conn->head.activity_ms = &base->last_activity_ms;
	stream->proto->open(stream->actx, &conn->head, now_ms);
	if (!tls_active(stream))
		return;
	conn->tls = net_tls_conn_new(stream->tls_ctx, base->fd,
				     stream->tls_handshake_timeout_ms > 0
					     ? now_ms + stream->tls_handshake_timeout_ms
					     : 0);
	if (!conn->tls)
	{
		LOG_WARN("client %s TLS setup failed: %s", base->peer, stream->tls_ctx->error);
		conn_close(stream, conn, NET_CLOSE_TLS);
		return;
	}
	(void)conn_tls_handshake(stream, conn);
}

static void
pool_on_close(void* ctx, net_tcp_conn_t* base)
{
	net_stream_t*		stream = ctx;
	net_stream_conn_t*	conn   = stream_conn(base);

	if (conn->tls)
	{
		net_tls_conn_close(conn->tls);
		conn->tls = NULL;
	}
	stream->proto->close(stream->actx, &conn->head);
	conn->head.read_closed = false;
	net_link_conn_reset(&conn->head);
}

static bool
pool_skip_idle(void* ctx, const net_tcp_conn_t* base)
{
	net_stream_t* stream = ctx;

	return stream->proto->busy(stream->actx, &stream_conn((net_tcp_conn_t*)base)->head);
}

static inline void
conn_tick(net_stream_t* stream, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	stream->proto->tick(stream->actx, &conn->head, now_ms, now_us);
	(void)conn_check_close_request(stream, conn);
}

/** @brief Outcome of one TLS or plain socket read or write. */
typedef enum
{
	IO_DONE,	/**< bytes moved */
	IO_RETRY,	/**< would block, or TLS wants the other direction */
	IO_EOF,		/**< the peer closed its side */
	IO_ERROR,	/**< the connection failed */
} io_status_t;

/* TLS or plain receive: the one place a medium's reads go through. */
static io_status_t
conn_recv(net_stream_conn_t* conn, u8* buf, u32 room, u32* got)
{
	s64 n;

	if (conn->tls)
	{
		int			len    = 0;
		net_tls_status_t	status = net_tls_conn_read(conn->tls, buf, (int)room, &len);

		if (status == NET_TLS_OK &&
		    len > 0)
		{
			*got = (u32)len;
			return IO_DONE;
		}
		if (status == NET_TLS_WANT_READ ||
		    status == NET_TLS_WANT_WRITE)
			return IO_RETRY;
		if (status != NET_TLS_ERROR)
			return IO_EOF;
		if (len == 0)
			LOG_WARN("client %s TLS read failed: %s", conn->base.peer, conn->tls->error);
		return IO_ERROR;
	}
	n = os_socket_recv(conn->base.fd, buf, room);
	if (n == 0)
		return IO_EOF;
	if (n < 0)
		return os_retry() ? IO_RETRY : IO_ERROR;
	*got = (u32)n;
	return IO_DONE;
}

/* TLS or plain send: the one place a medium's writes go through. */
static io_status_t
conn_send(net_stream_conn_t* conn, const u8* buf, u32 len, u32* sent)
{
	s64 n;

	if (conn->tls)
	{
		int			written = 0;
		net_tls_status_t	status  = net_tls_conn_write(conn->tls, buf, (int)len, &written);

		if (status == NET_TLS_OK &&
		    written > 0)
		{
			*sent = (u32)written;
			return IO_DONE;
		}
		if (status == NET_TLS_WANT_READ ||
		    status == NET_TLS_WANT_WRITE)
			return IO_RETRY;
		if (status == NET_TLS_ERROR &&
		    written == 0)
			LOG_WARN("client %s TLS write failed: %s", conn->base.peer, conn->tls->error);
		return IO_ERROR;
	}
	n = os_socket_send(conn->base.fd, buf, len);
	if (n < 0)
		return os_retry() ? IO_RETRY : IO_ERROR;
	*sent = (u32)n;
	return IO_DONE;
}

static void
conn_read(net_stream_t* stream, net_stream_conn_t* conn)
{
	u8		buf[NET_STREAM_RECV_MAX];
	u64		now_ms = os_now_ms();
	u64		now_us = os_now_us();
	u32		room;
	u32		got = 0;
	io_status_t	status;

	if (conn->head.read_closed)
		return;
	room = MIN(stream->proto->rx_room(stream->actx, &conn->head), (u32)sizeof(buf));
	if (room == 0)
	{
		LOG_WARN("client %s receive buffer full, closing", conn->base.peer);
		conn_close(stream, conn, NET_CLOSE_ERROR);
		return;
	}
	status = conn_recv(conn, buf, room, &got);
	if (status == IO_EOF)
	{
		conn->head.read_closed = true;
		stream->proto->eof(stream->actx, &conn->head, now_ms);
		if (conn_check_close_request(stream, conn))
			return;
		if (conn->tls ||
		    !stream->proto->busy(stream->actx, &conn->head))
			conn_close(stream, conn, NET_CLOSE_PEER);
		return;
	}
	if (status == IO_ERROR)
	{
		conn_close(stream, conn, NET_CLOSE_ERROR);
		return;
	}
	if (status == IO_RETRY)
		return;
	conn->base.last_activity_ms = now_ms;
	net_obs_bytes(stream->pool.obs, NET_FRAME_RECEIVED, got);
	stream->proto->feed(stream->actx, &conn->head, buf, got, now_ms, now_us);
	(void)conn_check_close_request(stream, conn);
}

/* The queued reply as the medium sees it: the adapter's due time, postponed by a link delay. */
static inline bool
conn_reply(net_stream_t* stream, net_stream_conn_t* conn, net_reply_t* reply)
{
	if (!stream->proto->reply(stream->actx, &conn->head, reply))
		return false;
	net_link_view(&conn->head, reply);
	return true;
}

/* A restart fault fired: every connection and the listener close; the step reopens the listener. */
static void
stream_go_down(net_stream_t* stream)
{
	LOG_WARN("restart fault: endpoint down");
	net_tcp_pool_close_conns(&stream->pool, NET_CLOSE_RESTART_FAULT);
	net_tcp_pool_close_listener(&stream->pool);
}

/* Reopens the listener of an endpoint a restart fault took down. */
static void
stream_reopen(net_stream_t* stream, u64 now_ms)
{
	net_link_t* link = &stream->pool.obs->link;

	if (net_tcp_pool_listen(&stream->pool, stream->bind.host, stream->bind.port) == 0)
	{
		net_link_reopened(link);
		LOG_INFO("restarted: listening again on %s:%u", stream->bind.host, stream->bind.port);
		return;
	}
	net_link_reopen_failed(link, now_ms, NET_STREAM_REOPEN_RETRY_MS);
	LOG_WARN("restart: cannot reopen %s:%u, retrying in %u ms", stream->bind.host, stream->bind.port,
		 NET_STREAM_REOPEN_RETRY_MS);
}

static void
conn_write(net_stream_t* stream, net_stream_conn_t* conn)
{
	net_reply_t	reply;
	u32		sent = 0;
	io_status_t	status;

	if (!conn_reply(stream, conn, &reply))
		return;
	if (reply.due_ms > os_now_ms())
		return;
	switch (net_link_reply(stream->pool.obs ? &stream->pool.obs->link : NULL, &conn->head, &reply,
			       os_now_ms()))
	{
	case NET_LINK_SEND: { } break;
	case NET_LINK_DROPPED:
	{
		stream->proto->reply_sent(stream->actx, &conn->head, reply.len - reply.sent);
		net_link_conn_reset(&conn->head);
		if (conn_check_close_request(stream, conn))
			return;
		if (!stream->proto->reply(stream->actx, &conn->head, &reply) &&
		    conn->head.read_closed)
			conn_close(stream, conn, NET_CLOSE_PEER);
		return;
	} break;
	case NET_LINK_CLOSE:
	{
		conn_close(stream, conn, NET_CLOSE_DISCONNECT_FAULT);
		return;
	} break;
	case NET_LINK_DOWN:
	{
		stream_go_down(stream);
		return;
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	if (reply.due_ms > os_now_ms())
		return;
	status = conn_send(conn, reply.buf + reply.sent, reply.len - reply.sent, &sent);
	if (status == IO_RETRY)
		return;
	if (status != IO_DONE)
	{
		conn_close(stream, conn, NET_CLOSE_ERROR);
		return;
	}
	conn->base.last_activity_ms = os_now_ms();
	net_obs_bytes(stream->pool.obs, NET_FRAME_SENT, sent);
	if (reply.sent + sent >= reply.len)
		net_link_conn_reset(&conn->head);
	stream->proto->reply_sent(stream->actx, &conn->head, sent);
	if (conn_check_close_request(stream, conn))
		return;
	if (!stream->proto->reply(stream->actx, &conn->head, &reply) &&
	    conn->head.read_closed)
		conn_close(stream, conn, NET_CLOSE_PEER);
}

static void
conn_hangup(net_stream_t* stream, net_stream_conn_t* conn)
{
	net_reply_t reply;

	if (stream->proto->reply(stream->actx, &conn->head, &reply))
	{
		/* A reply is queued: after EOF it is still sent, otherwise it is dropped with the peer. */
		if (!conn->head.read_closed)
			conn_close(stream, conn, NET_CLOSE_PEER);
		return;
	}
	if (stream->proto->busy(stream->actx, &conn->head))
	{
		conn_close(stream, conn, NET_CLOSE_PEER);	/* the close cancels the upstream request */
		return;
	}
	if (!conn->head.read_closed)
	{
		conn->head.read_closed = true;
		stream->proto->eof(stream->actx, &conn->head, os_now_ms());
		if (conn_check_close_request(stream, conn))
			return;
	}
	conn_close(stream, conn, NET_CLOSE_PEER);
}

/* Readiness of a TLS connection: the socket events only say when OpenSSL may make progress. */
static void
conn_handle_tls(net_stream_t* stream, net_stream_conn_t* conn, u32 revents, u64 now_ms)
{
	net_reply_t	reply;
	u32		tls_events;

	if (!conn->tls->handshake_done)
	{
		if (!conn_tls_handshake(stream, conn) ||
		    !conn->tls->handshake_done)
			return;
		if ((revents & (OS_WAIT_IN | OS_WAIT_HUP)) != 0 ||
		    conn_tls_buffered(stream, conn))
			conn_read(stream, conn);
		return;
	}
	tls_events = net_tls_conn_poll_events(conn->tls);
	if (!conn_reply(stream, conn, &reply))
	{
		/* WANT_WRITE from SSL_read must be retried as a read, never as an empty write. */
		if (tls_events != 0 ||
		    (revents & (OS_WAIT_IN | OS_WAIT_HUP)) != 0 ||
		    conn_tls_buffered(stream, conn))
			conn_read(stream, conn);
		return;
	}
	/* A duplex protocol is read while its reply is queued, then the reply is written as usual. */
	if (stream->proto->duplex &&
	    !stream->proto->busy(stream->actx, &conn->head) &&
	    ((revents & OS_WAIT_IN) != 0 ||
	     conn_tls_buffered(stream, conn)))
	{
		conn_read(stream, conn);
		if (!os_socket_valid(conn->base.fd) ||
		    !conn_reply(stream, conn, &reply))
			return;
	}
	/* A TLS write can need a read, but a delayed reply is never sent early and no new request
	 * is read meanwhile. poll reports a hangup even with no events: free the slot at once. */
	if (revents & OS_WAIT_HUP)
	{
		conn_close(stream, conn, NET_CLOSE_PEER);
		return;
	}
	if (tls_events != 0 ||
	    reply.due_ms <= now_ms)
		conn_write(stream, conn);
}

static void
conn_handle_revents(net_stream_t* stream, net_stream_conn_t* conn, u32 revents)
{
	if (!os_socket_valid(conn->base.fd))
		return;
	if (revents & (OS_WAIT_ERR | OS_WAIT_INVAL))
	{
		conn_close(stream, conn, NET_CLOSE_ERROR);
		return;
	}
	if (conn->tls)
	{
		conn_handle_tls(stream, conn, revents, os_now_ms());
		if (os_socket_valid(conn->base.fd))
			conn_tick(stream, conn, os_now_ms(), os_now_us());
		return;
	}
	if (revents & OS_WAIT_IN)
		conn_read(stream, conn);
	if (os_socket_valid(conn->base.fd) && (revents & OS_WAIT_OUT))
		conn_write(stream, conn);
	if (os_socket_valid(conn->base.fd) && (revents & OS_WAIT_HUP))
	{
		conn_hangup(stream, conn);
		return;
	}
	if (os_socket_valid(conn->base.fd))
		conn_tick(stream, conn, os_now_ms(), os_now_us());
}

static u32
build_poll_table(net_stream_t* stream, os_wait_entry_t* fds, net_tcp_conn_t** owners, u64 now_ms,
		 int* timeout)
{
	u32 count = net_tcp_pool_build_poll(&stream->pool, fds, owners, now_ms, timeout);

	net_link_down_timeout(stream->pool.obs ? &stream->pool.obs->link : NULL, now_ms, timeout);

	for (u32 i = 1; i < count; i++)
	{
		net_stream_conn_t*	conn = stream_conn(owners[i]);
		net_reply_t		reply;
		u64			deadline;
		u32			tls_events = conn->tls ? net_tls_conn_poll_events(conn->tls) : 0;

		if (conn->tls &&
		    !conn->tls->handshake_done)
		{
			fds[i].events = tls_events;
			if (conn->tls->handshake_deadline_ms == 0)
				continue;
			if (conn->tls->handshake_deadline_ms <= now_ms)
				*timeout = 0;
			else
				*timeout = MIN(*timeout, (int)(conn->tls->handshake_deadline_ms - now_ms));
			continue;
		}
		if (conn_reply(stream, conn, &reply))
		{
			if (reply.due_ms > now_ms)
				*timeout = MIN(*timeout, (int)(reply.due_ms - now_ms));
			if (conn->tls)
				fds[i].events = tls_events != 0 ? tls_events
								: (reply.due_ms <= now_ms ? OS_WAIT_OUT : 0);
			else
			{
				fds[i].events = reply.due_ms <= now_ms ? OS_WAIT_OUT : 0;
				if (reply.due_ms <= now_ms)
					*timeout = 0;
			}
			if (!stream->proto->duplex)
				continue;
			if (!stream->proto->busy(stream->actx, &conn->head))
			{
				fds[i].events |= OS_WAIT_IN;
				if (conn_tls_buffered(stream, conn))
					*timeout = 0;
			}
		}
		else if (stream->proto->busy(stream->actx, &conn->head))
			fds[i].events = tls_events;	/* upstream: read nothing new (plain: no events) */
		else
		{
			if (tls_events & OS_WAIT_OUT)
				fds[i].events = OS_WAIT_OUT;
			if (conn_tls_buffered(stream, conn))
			{
				fds[i].events |= OS_WAIT_IN;
				*timeout = 0;
			}
			if (conn->head.read_closed)
				*timeout = 0;
		}
		deadline = stream->proto->deadline(stream->actx, &conn->head, now_ms);
		if (deadline == 0)
			continue;
		if (deadline <= now_ms)
			*timeout = 0;
		else
			*timeout = MIN(*timeout, (int)(deadline - now_ms));
	}
	return count;
}

void
net_stream_init(net_stream_t* stream, const net_proto_t* proto, void* actx,
		void* states, u32 conn_count, u32 state_size, u32 idle_timeout_ms,
		net_obs_t* obs)
{
	memset(stream->slots, 0, sizeof(stream->slots));
	stream->states     = states;
	stream->state_size = state_size;
	stream->proto = proto;
	stream->actx  = actx;
	stream->tls_ctx = NULL;
	stream->tls_handshake_timeout_ms = 0;
	stream->bind  = (net_bind_t){ 0 };
	stream->pool  = (net_tcp_pool_t){
		.conns		 = &stream->slots[0].base,
		.conn_count	 = MIN(conn_count, (u32)NET_STREAM_MAX_CONNECTIONS),
		.conn_size	 = sizeof(stream->slots[0]),
		.idle_timeout_ms = idle_timeout_ms,
		.listen_fd	 = OS_SOCKET_INVALID,
		.obs		 = obs,
		.ctx		 = stream,
		.on_accept	 = pool_on_accept,
		.on_close	 = pool_on_close,
		.skip_idle	 = pool_skip_idle,
	};
	for (u32 i = 0; i < stream->pool.conn_count; i++)
	{
		stream->slots[i].base.fd = OS_SOCKET_INVALID;
		stream->slots[i].head.state = stream->states + (size_t)i * state_size;
	}
}

void
net_stream_set_tls(net_stream_t* stream, net_tls_ctx_t* ctx, u32 handshake_timeout_ms)
{
	stream->tls_ctx			 = ctx;
	stream->tls_handshake_timeout_ms = handshake_timeout_ms;
}

int
net_stream_listen(net_stream_t* stream, const char* address, u16 port)
{
	int rc;

	net_bind_remember(&stream->bind, address, port);
	rc = net_tcp_pool_listen(&stream->pool, address, port);
	/* Port 0: a restart must come back on the port the OS gave. */
	if (rc == 0 &&
	    port == 0)
		stream->bind.port = os_socket_port(stream->pool.listen_fd);
	return rc;
}

bool
net_stream_listening(const net_stream_t* stream)
{
	return os_socket_valid(stream->pool.listen_fd);
}

s32
net_stream_step(net_stream_t* stream, s32 max_wait_ms)
{
	os_wait_entry_t	fds[NET_STREAM_MAX_CONNECTIONS + 1];
	net_tcp_conn_t*	owners[NET_STREAM_MAX_CONNECTIONS + 1];
	u32		count;
	int		timeout;
	u64		now_ms = os_now_ms();

	if (stream->pool.obs &&
	    net_link_reopen_due(&stream->pool.obs->link, now_ms))
		stream_reopen(stream, now_ms);
	net_tcp_pool_close_idle(&stream->pool, now_ms);
	close_stalled_handshakes(stream, now_ms);
	for (u32 i = 0; i < stream->pool.conn_count; i++)
	{
		net_stream_conn_t* conn = stream_conn((net_tcp_conn_t*)((u8*)stream->pool.conns +
								  (size_t)i * stream->pool.conn_size));

		if (os_socket_valid(conn->base.fd))
			conn_tick(stream, conn, now_ms, os_now_us());
	}

	count = build_poll_table(stream, fds, owners, now_ms, &timeout);
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(stream->pool.obs, fds, count, timeout) < 0)
		return STEP_CONTINUE;	/* EINTR: the caller re-checks stop */
	now_ms = os_now_ms();
	net_tcp_pool_close_idle(&stream->pool, now_ms);
	close_stalled_handshakes(stream, now_ms);
	/*
	 * The wait hook has stepped the remotes: timers are due, and forwarded replies that arrived
	 * are queued now, before the sockets' events (a connection with input ticks after reading).
	 */
	for (u32 i = 1; i < count; i++)
	{
		net_stream_conn_t* conn = stream_conn(owners[i]);

		if (os_socket_valid(conn->base.fd) &&
		    !(fds[i].revents & OS_WAIT_IN))
			conn_tick(stream, conn, now_ms, os_now_us());
	}
	for (u32 i = 0; i < count; i++)
	{
		net_stream_conn_t*	conn    = stream_conn(owners[i]);
		u32			revents = fds[i].revents;

		if (revents == 0 &&
		    !(conn && os_socket_valid(conn->base.fd) && conn_tls_buffered(stream, conn)))
			continue;
		if (!conn)
		{
			if (net_stream_listening(stream))	/* a restart fault may have closed it */
				net_tcp_pool_accept(&stream->pool);
			continue;
		}
		conn_handle_revents(stream, conn, revents);
	}
	return STEP_CONTINUE;
}

void
net_stream_close(net_stream_t* stream)
{
	net_tcp_pool_close_all(&stream->pool);
}
