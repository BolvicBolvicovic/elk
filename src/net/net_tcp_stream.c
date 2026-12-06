/**
 * @file
 * @brief Generic TCP stream medium over net_tcp_pool, driving a net_proto_t adapter.
 */
#define _GNU_SOURCE
#include "net/net_tcp_stream.h"
#include "elk.h"
#include "net/net_obs.h"
#include "os/os_time.h"
#include "vlib/macros.h"
#include <string.h>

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
	    !stream->proto->close_requested(stream->actx, conn))
		return false;
	conn_close(stream, conn, NET_CLOSE_DISCONNECT_FAULT);
	return true;
}

static void
pool_on_accept(void* ctx, net_tcp_conn_t* base, u64 now_ms)
{
	net_stream_t* stream = ctx;

	stream->proto->open(stream->actx, (net_stream_conn_t*)base, now_ms);
}

static void
pool_on_close(void* ctx, net_tcp_conn_t* base)
{
	net_stream_t*		stream = ctx;
	net_stream_conn_t*	conn   = (net_stream_conn_t*)base;

	stream->proto->close(stream->actx, conn);
	conn->read_closed = false;
}

static bool
pool_skip_idle(void* ctx, const net_tcp_conn_t* base)
{
	net_stream_t* stream = ctx;

	return stream->proto->busy(stream->actx, (net_stream_conn_t*)base);
}

static inline void
conn_tick(net_stream_t* stream, net_stream_conn_t* conn, u64 now_ms, u64 now_us)
{
	stream->proto->tick(stream->actx, conn, now_ms, now_us);
	(void)conn_check_close_request(stream, conn);
}

static void
conn_read(net_stream_t* stream, net_stream_conn_t* conn)
{
	u8	buf[NET_STREAM_RECV_MAX];
	u64	now_ms = os_now_ms();
	u64	now_us = os_now_us();
	u32	room;
	s64	got;

	if (conn->read_closed)
		return;
	room = MIN(stream->proto->rx_room(stream->actx, conn), (u32)sizeof(buf));
	got  = os_socket_recv(conn->base.fd, buf, room);
	if (got == 0)
	{
		conn->read_closed = true;
		stream->proto->eof(stream->actx, conn, now_ms);
		if (conn_check_close_request(stream, conn))
			return;
		if (!stream->proto->busy(stream->actx, conn))
			conn_close(stream, conn, NET_CLOSE_PEER);
		return;
	}
	if (got < 0 &&
	    !os_retry())
	{
		conn_close(stream, conn, NET_CLOSE_ERROR);
		return;
	}
	if (got < 0)
		return;
	conn->base.last_activity_ms = now_ms;
	stream->proto->feed(stream->actx, conn, buf, (u32)got, now_ms, now_us);
	(void)conn_check_close_request(stream, conn);
}

static void
conn_write(net_stream_t* stream, net_stream_conn_t* conn)
{
	net_reply_t	reply;
	s64		sent;

	if (!stream->proto->reply(stream->actx, conn, &reply))
		return;
	if (reply.due_ms > os_now_ms())
		return;
	sent = os_socket_send(conn->base.fd, reply.buf + reply.sent, reply.len - reply.sent);
	if (sent < 0)
	{
		if (os_retry())
			return;
		conn_close(stream, conn, NET_CLOSE_ERROR);
		return;
	}
	conn->base.last_activity_ms = os_now_ms();
	stream->proto->reply_sent(stream->actx, conn, (u32)sent);
	if (!stream->proto->reply(stream->actx, conn, &reply) &&
	    conn->read_closed)
		conn_close(stream, conn, NET_CLOSE_PEER);
}

static void
conn_hangup(net_stream_t* stream, net_stream_conn_t* conn)
{
	net_reply_t reply;

	if (stream->proto->reply(stream->actx, conn, &reply))
	{
		/* A reply is queued: after EOF it is still sent, otherwise it is dropped with the peer. */
		if (!conn->read_closed)
			conn_close(stream, conn, NET_CLOSE_PEER);
		return;
	}
	if (stream->proto->busy(stream->actx, conn))
	{
		conn_close(stream, conn, NET_CLOSE_PEER);	/* the close cancels the upstream request */
		return;
	}
	if (!conn->read_closed)
	{
		conn->read_closed = true;
		stream->proto->eof(stream->actx, conn, os_now_ms());
		if (conn_check_close_request(stream, conn))
			return;
	}
	conn_close(stream, conn, NET_CLOSE_PEER);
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

	for (u32 i = 1; i < count; i++)
	{
		net_stream_conn_t*	conn = (net_stream_conn_t*)owners[i];
		net_reply_t		reply;
		u64			deadline;

		if (stream->proto->reply(stream->actx, conn, &reply))
		{
			if (reply.due_ms <= now_ms)
			{
				fds[i].events = OS_WAIT_OUT;
				*timeout = 0;
			}
			else
			{
				fds[i].events = 0;
				*timeout = MIN(*timeout, (int)(reply.due_ms - now_ms));
			}
			continue;
		}
		if (stream->proto->busy(stream->actx, conn))
			fds[i].events = 0;	/* upstream: read nothing meanwhile */
		else if (conn->read_closed)
			*timeout = 0;
		deadline = stream->proto->deadline(stream->actx, conn, now_ms);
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
		net_stream_conn_t* conns, u32 conn_count, u32 conn_size, u32 idle_timeout_ms,
		net_obs_t* obs)
{
	stream->proto = proto;
	stream->actx  = actx;
	stream->pool  = (net_tcp_pool_t){
		.conns		 = &conns->base,
		.conn_count	 = MIN(conn_count, (u32)NET_STREAM_MAX_CONNECTIONS),
		.conn_size	 = conn_size,
		.idle_timeout_ms = idle_timeout_ms,
		.listen_fd	 = OS_SOCKET_INVALID,
		.obs		 = obs,
		.ctx		 = stream,
		.on_accept	 = pool_on_accept,
		.on_close	 = pool_on_close,
		.skip_idle	 = pool_skip_idle,
	};
	for (u32 i = 0; i < stream->pool.conn_count; i++)
		((net_stream_conn_t*)((u8*)conns + (size_t)i * conn_size))->base.fd = OS_SOCKET_INVALID;
}

int
net_stream_listen(net_stream_t* stream, const char* bind_address, u16 port)
{
	return net_tcp_pool_listen(&stream->pool, bind_address, port);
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

	net_tcp_pool_close_idle(&stream->pool, now_ms);
	for (u32 i = 0; i < stream->pool.conn_count; i++)
	{
		net_stream_conn_t* conn = (net_stream_conn_t*)((u8*)stream->pool.conns +
							       (size_t)i * stream->pool.conn_size);

		if (os_socket_valid(conn->base.fd))
			conn_tick(stream, conn, now_ms, os_now_us());
	}

	count = build_poll_table(stream, fds, owners, now_ms, &timeout);
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(stream->pool.obs, fds, count, timeout) < 0)
		return ELK_STEP_CONTINUE;	/* EINTR: the caller re-checks stop */
	now_ms = os_now_ms();
	net_tcp_pool_close_idle(&stream->pool, now_ms);
	/*
	 * The wait hook has stepped the remotes: timers are due, and forwarded replies that arrived
	 * are queued now, before the sockets' events (a connection with input ticks after reading).
	 */
	for (u32 i = 1; i < count; i++)
	{
		net_stream_conn_t* conn = (net_stream_conn_t*)owners[i];

		if (os_socket_valid(conn->base.fd) &&
		    !(fds[i].revents & OS_WAIT_IN))
			conn_tick(stream, conn, now_ms, os_now_us());
	}
	for (u32 i = 0; i < count; i++)
	{
		net_stream_conn_t*	conn    = (net_stream_conn_t*)owners[i];
		u32			revents = fds[i].revents;

		if (revents == 0)
			continue;
		if (!conn)
		{
			net_tcp_pool_accept(&stream->pool);
			continue;
		}
		conn_handle_revents(stream, conn, revents);
	}
	return ELK_STEP_CONTINUE;
}

void
net_stream_close(net_stream_t* stream)
{
	net_tcp_pool_close_all(&stream->pool);
}
