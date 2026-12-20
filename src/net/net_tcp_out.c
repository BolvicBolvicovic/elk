/**
 * @file
 * @brief Generic outbound TCP stream medium driving a net_out_proto_t adapter.
 */
#include "util/step.h"
#include "net/net_tcp_out.h"
#include "elk.h"
#include "net/net_link.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

static inline net_link_t*
out_link(net_tcp_out_t* out)
{
	return out->obs ? &out->obs->link : NULL;
}

/* Wait of a pending deadline, at most one second. */
static inline int
out_until(u64 at_ms, u64 now_ms)
{
	return at_ms <= now_ms ? 0 : (int)MIN(at_ms - now_ms, (u64)1000);
}

/* Forgets the queue and the fault decision of its head frame. */
static void
out_queue_reset(net_tcp_out_t* out)
{
	out->frames    = 0;
	out->tx_len    = 0;
	out->head_sent = 0;
	net_link_conn_reset(&out->head);
}

/* Ends the connection (or the attempt) and schedules the next one. */
static void
out_close(net_tcp_out_t* out, net_close_reason_t reason, u64 now_ms)
{
	bool was_up = out->state == NET_OUT_UP;

	if (out->tls)
		net_tls_conn_close(out->tls);	/* before the socket: it sends close_notify */
	out->tls              = NULL;
	out->handshaking      = false;
	out->write_wants_read = false;
	if (os_socket_valid(out->fd))
		os_socket_close(out->fd);
	out->fd    = OS_SOCKET_INVALID;
	out->state = NET_OUT_DOWN;
	out_queue_reset(out);
	if (reason == NET_CLOSE_RESTART_FAULT)
		out->retry_at_ms = out_link(out)->restart.reopen_at_ms;	/* the down time is the link's; the backoff stays */
	else
	{
		if (was_up &&
		    now_ms - out->up_since_ms >= out->opt.stable_ms)
			out->backoff_ms = out->opt.backoff_min_ms;
		out->retry_at_ms = now_ms + out->backoff_ms;
		out->backoff_ms  = MIN(out->backoff_ms * 2, out->opt.backoff_max_ms);
	}
	if (was_up)
	{
		LOG_INFO("%s: connection closed, reconnecting", out->peer);
		out->proto->disconnected(out->actx, reason, now_ms);
	}
}

static void
out_connect_start(net_tcp_out_t* out, u64 now_ms)
{
	const os_addr_t*	addr = &out->addrs[out->addr_next++ % out->addr_count];
	int			rc;

	out->fd = os_socket_open(addr, false);
	if (!os_socket_valid(out->fd))
	{
		LOG_WARN("%s: socket: %s", out->peer, os_last_error_text());
		out_close(out, NET_CLOSE_ERROR, now_ms);
		return;
	}
	rc = os_connect(out->fd, addr);
	if (rc < 0)
	{
		LOG_DEBUG("%s: connect: %s", out->peer, os_last_error_text());
		out_close(out, NET_CLOSE_ERROR, now_ms);
		return;
	}
	out->state               = NET_OUT_CONNECTING;
	out->connect_deadline_ms = now_ms + out->opt.connect_timeout_ms;
}

static void
out_connected(net_tcp_out_t* out, u64 now_ms)
{
	(void)os_tcp_nodelay(out->fd);
	out->state       = NET_OUT_UP;
	out->up_since_ms = now_ms;
	out_queue_reset(out);
	LOG_INFO("%s: connected", out->peer);
	out->proto->connected(out->actx, now_ms);
}

/* Moves the TLS handshake on; the adapter hears `connected` once it is done. */
static void
out_handshake(net_tcp_out_t* out, u64 now_ms)
{
	net_tls_status_t status = net_tls_conn_handshake(out->tls);

	switch (status)
	{
	case NET_TLS_OK:
	{
		out->handshaking = false;
		out_connected(out, now_ms);
	} break;
	case NET_TLS_WANT_READ:
	case NET_TLS_WANT_WRITE: { } break;
	default:
	{
		LOG_WARN("%s: TLS handshake failed: %s", out->peer,
			 status == NET_TLS_EOF ? "the server closed the connection" : out->tls->error);
		out_close(out, NET_CLOSE_ERROR, now_ms);
	} break;
	}
}

/* The connect finished or its time is up: the socket error says which. */
static void
out_connect_check(net_tcp_out_t* out, u64 now_ms)
{
	int status = os_connect_status(out->fd);

	if (status == 0 &&
	    out->tls_on)
	{
		out->tls = net_tls_client_conn_new(&out->tls_ctx, out->fd, out->tls_name);
		if (!out->tls)
		{
			LOG_WARN("%s: TLS: %s", out->peer, out->tls_ctx.error);
			out_close(out, NET_CLOSE_ERROR, now_ms);
			return;
		}
		(void)os_tcp_nodelay(out->fd);
		out->handshaking         = true;
		out->connect_deadline_ms = now_ms + out->opt.connect_timeout_ms;	/* the handshake has its own */
		out_handshake(out, now_ms);
	}
	else if (status == 0)
		out_connected(out, now_ms);
	else
	{
		LOG_DEBUG("%s: connect: %s", out->peer, os_error_text(status));
		out_close(out, NET_CLOSE_ERROR, now_ms);
	}
}

/* Timers that are not socket events: the reopen after a restart fault, the retry, the connect timeout. */
static void
out_maintain(net_tcp_out_t* out, u64 now_ms)
{
	net_link_t* link = out_link(out);

	if (out->state == NET_OUT_DOWN &&
	    net_link_reopen_due(link, now_ms))
		net_link_reopened(link);
	if (out->state == NET_OUT_DOWN &&
	    !(link && link->restart.down) &&
	    now_ms >= out->retry_at_ms)
		out_connect_start(out, now_ms);
	if (out->state == NET_OUT_CONNECTING &&
	    out->handshaking &&
	    now_ms >= out->connect_deadline_ms)
	{
		LOG_WARN("%s: TLS handshake timed out", out->peer);
		out_close(out, NET_CLOSE_ERROR, now_ms);
	}
	else if (out->state == NET_OUT_CONNECTING &&
		 now_ms >= out->connect_deadline_ms)
	{
		/* SO_ERROR is 0 while the connect is still in progress, so only a writable socket
		 * finished it; otherwise the time is up. */
		os_wait_entry_t	fd = { .fd = out->fd, .events = OS_WAIT_OUT };

		if (os_wait(&fd, 1, 0) > 0)
			out_connect_check(out, now_ms);
		else
		{
			LOG_DEBUG("%s: connect: timed out", out->peer);
			out_close(out, NET_CLOSE_ERROR, now_ms);
		}
	}
}

/* Drops the head frame from the queue. */
static void
out_pop(net_tcp_out_t* out)
{
	u32 len = out->frame_len[0];

	memmove(out->tx, out->tx + len, out->tx_len - len);
	memmove(out->frame_len, out->frame_len + 1, (out->frames - 1) * sizeof(out->frame_len[0]));
	out->tx_len   -= len;
	out->frames--;
	out->head_sent = 0;
	net_link_conn_reset(&out->head);
}

/* The head frame as net_link sees it: its bytes, and the due time of a link delay. */
static inline net_reply_t
out_head(const net_tcp_out_t* out)
{
	net_reply_t reply = { .buf = (u8*)out->tx, .len = out->frame_len[0], .sent = out->head_sent };

	net_link_view(&out->head, &reply);
	return reply;
}

/* Writes queued frames while the socket takes them. */
static void
out_write(net_tcp_out_t* out)
{
	while (out->state == NET_OUT_UP &&
	       out->frames > 0)
	{
		net_reply_t	reply  = out_head(out);
		u64		now_ms = os_now_ms();
		s64		n;

		if (reply.due_ms > now_ms)
			return;
		switch (net_link_reply(out_link(out), &out->head, &reply, now_ms))
		{
		case NET_LINK_SEND: { } break;
		case NET_LINK_DROPPED: { out_pop(out); continue; } break;
		case NET_LINK_CLOSE: { out_close(out, NET_CLOSE_DISCONNECT_FAULT, now_ms); return; } break;
		case NET_LINK_DOWN:
		{
			LOG_WARN("restart fault: %s down", out->peer);
			out_close(out, NET_CLOSE_RESTART_FAULT, now_ms);
			return;
		} break;
		default: { INVALID_CODE_PATH; } break;
		}
		if (reply.due_ms > now_ms)
			return;
		if (out->tls)
		{
			int			put = 0;
			net_tls_status_t	st  = net_tls_conn_write(out->tls, reply.buf + reply.sent,
								 (int)(reply.len - reply.sent), &put);

			out->write_wants_read = st == NET_TLS_WANT_READ;
			if (st == NET_TLS_WANT_READ ||
			    st == NET_TLS_WANT_WRITE)
				return;		/* the same bytes are offered again once the socket is ready */
			if (st != NET_TLS_OK)
			{
				LOG_DEBUG("%s: TLS write: %s", out->peer, st == NET_TLS_EOF ? "closed" : out->tls->error);
				out_close(out, NET_CLOSE_ERROR, now_ms);
				return;
			}
			n = put;
		}
		else
		{
			n = os_socket_send(out->fd, reply.buf + reply.sent, reply.len - reply.sent);
			if (n < 0)
			{
				if (!os_retry())
					out_close(out, NET_CLOSE_ERROR, now_ms);
				return;
			}
		}
		net_obs_bytes(out->obs, NET_FRAME_SENT, (u32)n);
		out->head_sent += (u32)n;
		if (out->head_sent < out->frame_len[0])
			return;
		out_pop(out);
	}
}

/* Reads what the TLS session holds: it decrypts a record at a time, and what it has already
 * decrypted does not wake the socket, so it reads until the session wants more. */
static void
out_read_tls(net_tcp_out_t* out)
{
	u8	buf[NET_OUT_RECV_MAX];

	while (out->state == NET_OUT_UP &&
	       !out->proto->close_requested(out->actx))
	{
		int			n  = 0;
		u64			now_ms = os_now_ms();
		net_tls_status_t	st = net_tls_conn_read(out->tls, buf, sizeof(buf), &n);

		switch (st)
		{
		case NET_TLS_OK:
		{
			net_obs_bytes(out->obs, NET_FRAME_RECEIVED, (u32)n);
			out->proto->feed(out->actx, buf, (u32)n, now_ms);
		} break;
		case NET_TLS_WANT_READ:
		case NET_TLS_WANT_WRITE: { return; } break;
		case NET_TLS_EOF: { out_close(out, NET_CLOSE_PEER, now_ms); } break;
		default:
		{
			LOG_DEBUG("%s: TLS read: %s", out->peer, out->tls->error);
			out_close(out, NET_CLOSE_ERROR, now_ms);
		} break;
		}
	}
}

static void
out_read(net_tcp_out_t* out)
{
	u8	buf[NET_OUT_RECV_MAX];
	u64	now_ms = os_now_ms();
	s64	n;

	if (out->tls)
	{
		out_read_tls(out);
		return;
	}
	n = os_socket_recv(out->fd, buf, sizeof(buf));
	if (n == 0)
	{
		out_close(out, NET_CLOSE_PEER, now_ms);
		return;
	}
	if (n < 0)
	{
		if (!os_retry())
			out_close(out, NET_CLOSE_ERROR, now_ms);
		return;
	}
	net_obs_bytes(out->obs, NET_FRAME_RECEIVED, (u32)n);
	out->proto->feed(out->actx, buf, (u32)n, now_ms);
}

/* The adapter's timers, then what it asked for. */
static void
out_tick(net_tcp_out_t* out)
{
	u64 now_ms = os_now_ms();

	if (out->state != NET_OUT_UP)
		return;
	out->proto->tick(out->actx, now_ms);
	if (out->proto->close_requested(out->actx))
		out_close(out, NET_CLOSE_ERROR, now_ms);
}

bool
net_tcp_out_init(net_tcp_out_t* out, const net_out_proto_t* proto, void* actx, const char* host,
		 u16 port, const net_tcp_out_options_t* options, net_obs_t* obs)
{
	memset(out, 0, sizeof(*out));
	out->proto = proto;
	out->actx  = actx;
	out->obs   = obs;
	out->fd    = OS_SOCKET_INVALID;
	if (options)
		out->opt = *options;
	if (out->opt.backoff_min_ms == 0)
		out->opt.backoff_min_ms = NET_OUT_BACKOFF_MIN_MS;
	if (out->opt.backoff_max_ms == 0)
		out->opt.backoff_max_ms = NET_OUT_BACKOFF_MAX_MS;
	if (out->opt.backoff_max_ms < out->opt.backoff_min_ms)
		out->opt.backoff_max_ms = out->opt.backoff_min_ms;
	if (out->opt.connect_timeout_ms == 0)
		out->opt.connect_timeout_ms = NET_OUT_CONNECT_MS;
	if (out->opt.stable_ms == 0)
		out->opt.stable_ms = NET_OUT_STABLE_MS;
	out->backoff_ms = out->opt.backoff_min_ms;
	net_bind_remember(&out->target, host, port);
	snprintf(out->peer, sizeof(out->peer), "%s:%u", out->target.host, (unsigned)port);
	out->addr_count = os_resolve(host, port, false, out->addrs, NET_OUT_ADDR_MAX);
	if (out->addr_count == 0)
	{
		LOG_WARN("cannot resolve host '%s'", host);
		return false;
	}
	if (out->opt.tls)
	{
		const char* name = out->opt.tls_name ? out->opt.tls_name : host;

		if (strlen(name) >= sizeof(out->tls_name))
		{
			LOG_WARN("%s: TLS server name is longer than %zu characters", out->peer, sizeof(out->tls_name) - 1);
			return false;
		}
		snprintf(out->tls_name, sizeof(out->tls_name), "%s", name);
		if (!net_tls_client_ctx_init(&out->tls_ctx, out->opt.tls))
		{
			LOG_WARN("%s: TLS: %s", out->peer, out->tls_ctx.error);
			return false;
		}
		out->tls_on = true;
	}
	out->opt.tls      = NULL;	/* borrowed for this call only */
	out->opt.tls_name = NULL;
	return true;
}

s32
net_tcp_out_step(net_tcp_out_t* out, s32 max_wait_ms)
{
	os_wait_entry_t	fd      = { .fd = OS_SOCKET_INVALID };
	u32		count   = 0;
	int		timeout = 1000;
	u64		now_ms  = os_now_ms();

	out_maintain(out, now_ms);
	out_tick(out);
	out_write(out);

	now_ms = os_now_ms();
	switch (out->state)
	{
	case NET_OUT_DOWN:
	{
		net_link_t* link = out_link(out);

		if (link &&
		    link->restart.down)
			net_link_down_timeout(link, now_ms, &timeout);
		else
			timeout = out_until(out->retry_at_ms, now_ms);
	} break;
	case NET_OUT_CONNECTING:
	{
		fd      = (os_wait_entry_t){ .fd = out->fd, .events = out->handshaking ?
					  net_tls_conn_poll_events(out->tls) : OS_WAIT_OUT };
		count   = 1;
		timeout = out_until(out->connect_deadline_ms, now_ms);
	} break;
	case NET_OUT_UP:
	{
		u64 deadline = out->proto->deadline(out->actx, now_ms);

		fd    = (os_wait_entry_t){ .fd = out->fd, .events = OS_WAIT_IN };
		count = 1;
		if (out->frames > 0)
		{
			net_reply_t head = out_head(out);

			if (head.due_ms > now_ms)
				timeout = MIN(timeout, out_until(head.due_ms, now_ms));
			else if (!out->write_wants_read)
				fd.events |= OS_WAIT_OUT;
		}
		if (out->tls)
			fd.events |= net_tls_conn_poll_events(out->tls) & OS_WAIT_OUT;
		if (deadline != 0)
			timeout = MIN(timeout, out_until(deadline, now_ms));
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(out->obs, &fd, count, timeout) < 0)
		return STEP_CONTINUE;	/* EINTR: the caller re-checks stop */

	now_ms = os_now_ms();
	if (count == 1 &&
	    fd.revents != 0)
	{
		if (out->state == NET_OUT_CONNECTING &&
		    out->handshaking)
			out_handshake(out, now_ms);
		else if (out->state == NET_OUT_CONNECTING)
			out_connect_check(out, now_ms);
		else if (out->state == NET_OUT_UP)
		{
			if (fd.revents & (OS_WAIT_ERR | OS_WAIT_INVAL))
				out_close(out, NET_CLOSE_ERROR, now_ms);
			else if (fd.revents & (OS_WAIT_IN | OS_WAIT_HUP))
				out_read(out);
		}
	}
	out_maintain(out, now_ms);
	out_tick(out);
	out_write(out);
	return STEP_CONTINUE;
}

bool
net_tcp_out_fits(const net_tcp_out_t* out, u32 len)
{
	return out->state == NET_OUT_UP &&
	       len > 0 &&
	       len <= NET_OUT_TX_MAX - out->tx_len &&
	       out->frames < NET_OUT_FRAMES_MAX;
}

bool
net_tcp_out_send(net_tcp_out_t* out, const u8* data, u32 len)
{
	u32 room = NET_OUT_TX_MAX - out->tx_len;
	u32 kept;

	if (!net_tcp_out_fits(out, len))
		return false;
	memcpy(out->tx + out->tx_len, data, len);
	kept = net_frame_trace(out->obs, NET_FRAME_SENT, out->peer, out->tx + out->tx_len, len, room);
	if (kept == 0)
		return true;	/* the frame hook dropped it */
	out->frame_len[out->frames++] = kept;
	out->tx_len                  += kept;
	return true;
}

u32
net_tcp_out_pending(const net_tcp_out_t* out)
{
	return out->tx_len - out->head_sent;
}

bool
net_tcp_out_wait_entry(net_tcp_out_t* out, os_wait_entry_t* e, u64 now_ms, u64* until_ms)
{
	*e   = (os_wait_entry_t){ .fd = OS_SOCKET_INVALID };
	*until_ms = 0;

	switch (out->state)
	{
	case NET_OUT_DOWN:
	{
		net_link_t* link = out_link(out);

		if (link &&
		    link->restart.down)
			*until_ms = link->restart.reopen_at_ms;
		else
			*until_ms = out->retry_at_ms;
	} break;
	case NET_OUT_CONNECTING:
	{
		e->fd     = out->fd;
		e->events = out->handshaking ? net_tls_conn_poll_events(out->tls) : OS_WAIT_OUT;
		*until_ms = out->connect_deadline_ms;
	} break;
	case NET_OUT_UP:
	{
		u64 deadline = out->proto->deadline(out->actx, now_ms);

		e->fd     = out->fd;
		e->events = OS_WAIT_IN;
		if (out->frames > 0)
		{
			net_reply_t head = out_head(out);

			if (head.due_ms > now_ms)
				*until_ms = head.due_ms;
			else if (!out->write_wants_read)
				e->events |= OS_WAIT_OUT;
		}
		if (out->tls)
			e->events |= net_tls_conn_poll_events(out->tls) & OS_WAIT_OUT;
		if (deadline != 0 &&
		    (*until_ms == 0 || deadline < *until_ms))
			*until_ms = deadline;
	} break;
	default:
	{
		INVALID_CODE_PATH;
	} break;
	}
	return os_socket_valid(e->fd);
}

void
net_tcp_out_close(net_tcp_out_t* out)
{
	if (out->state == NET_OUT_UP)
		out->proto->disconnected(out->actx, NET_CLOSE_ENDPOINT_STOP, os_now_ms());
	if (out->tls)
		net_tls_conn_close(out->tls);
	out->tls = NULL;
	if (os_socket_valid(out->fd))
		os_socket_close(out->fd);
	out->fd    = OS_SOCKET_INVALID;
	out->state = NET_OUT_DOWN;
	out_queue_reset(out);
	net_tls_ctx_close(&out->tls_ctx);
}
