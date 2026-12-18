/**
 * @file
 * @brief Generic byte-stream medium for one serial line, PTY or host fd, driving a net_proto_t adapter.
 */
#define _GNU_SOURCE
#include "util/step.h"
#include "net/net_serial_stream.h"
#include "elk.h"
#include "net/net_link.h"
#include "net/net_obs.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

void
net_serial_init(net_serial_t* line, const net_proto_t* proto, void* actx, void* state,
		os_serial_t fd, const os_rs485_t* rs485, u32 baud, u32 char_bits, u32 pace_char_us,
		net_obs_t* obs)
{
	*line = (net_serial_t){
		.proto = proto, .actx = actx, .fd = fd, .obs = obs, .pace_char_us = pace_char_us,
	};
	net_conn_t* conn = &line->head;

	line->conn  = conn;
	conn->state = state;
	conn->read_closed = false;
	net_link_conn_reset(conn);
	serial_rts_init(&line->rts, fd, rs485, baud, char_bits);
	proto->open(actx, conn, os_now_ms());
}

void
net_serial_close(net_serial_t* line)
{
	serial_rts_abort(&line->rts);
	line->tx_held = 0;
	line->tx_start_us = 0;
	net_link_conn_reset(line->conn);
	line->proto->close(line->actx, line->conn);
}

/* A restart fault fired: the adapter forgets partial frames, the reply and what is upstream, and
 * the line stays silent (input is read and discarded) until the link's down time has passed. The
 * fd is borrowed (a PTY, a host fd, a port opened with its settings), so it is not closed. */
static void
serial_go_down(net_serial_t* line)
{
	LOG_WARN("%s: restart fault: line down", line->proto->name);
	net_serial_close(line);
	line->conn->read_closed = false;
}

/* Reads what the line has. While the adapter is busy with no reply queued (a request is
 * upstream) whatever arrives is not answered: it is read and dropped. */
static void
serial_read(net_serial_t* line, u64 now_ms, u64 now_us)
{
	const net_proto_t*	proto = line->proto;
	u8			buf[NET_SERIAL_RECV_MAX];
	bool			drop  = proto->busy(line->actx, line->conn);
	u32			room  = drop ? (u32)sizeof(buf)
					     : MIN(proto->rx_room(line->actx, line->conn), (u32)sizeof(buf));
	s64			got;

	if (line->conn->read_closed)
		return;
	if (room == 0)
	{
		LOG_WARN("%s: receive buffer full, closing the line", proto->name);
		line->conn->read_closed = true;
		return;
	}
	got = os_serial_read(line->fd, buf, room);
	if (got > 0)
	{
		net_obs_bytes(line->obs, NET_FRAME_RECEIVED, (u32)got);
		if (drop)
			LOG_DEBUG("%s: %lld byte(s) received while a request is upstream, ignored",
				  proto->name, (long long)got);
		else
			proto->feed(line->actx, line->conn, buf, (u32)got, now_ms, now_us);
		return;
	}
	if (got < 0 &&
	    os_retry())
		return;
	line->conn->read_closed = true;
	proto->eof(line->actx, line->conn, now_ms);
}

/* Writes the queued reply once due; false when the line failed. Under RS485_RTS the reply stays
 * with the adapter (busy) until RTS is released. */
static bool
serial_write(net_serial_t* line)
{
	const net_proto_t*	proto  = line->proto;
	bool			manual = serial_rts_on(&line->rts);
	net_reply_t		reply;
	net_link_action_t	action;
	u32			off;
	u32			want;
	s64			sent;

	if (!proto->reply(line->actx, line->conn, &reply))
		return true;
	net_link_view(line->conn, &reply);
	if (reply.due_ms > os_now_ms())
		return true;
	/* A disconnect has no meaning on a line: it drops the reply like a drop. */
	action = net_link_reply(line->obs ? &line->obs->link : NULL, line->conn, &reply, os_now_ms());
	if (action == NET_LINK_DOWN)
	{
		serial_go_down(line);
		return true;
	}
	if (action != NET_LINK_SEND)
	{
		proto->reply_sent(line->actx, line->conn, reply.len - reply.sent);
		return true;
	}
	if (reply.due_ms > os_now_ms())
		return true;
	off = reply.sent + line->tx_held;

	if (manual)
	{
		if (off < reply.len &&
		    line->rts.phase == RTS_IDLE)
			serial_rts_begin(&line->rts);
		if (serial_rts_advance(&line->rts) == RTS_IDLE)
		{
			net_link_conn_reset(line->conn);
			proto->reply_sent(line->actx, line->conn, reply.len - reply.sent);
			line->tx_held = 0;
			line->tx_start_us = 0;
			return true;
		}
		if (off >= reply.len ||
		    line->rts.phase != RTS_SEND)
			return true;
	}

	want = reply.len - off;
	if (line->pace_char_us != 0)
	{
		/* Character j is on the wire from tx_start_us + j * t_char and complete one character
		 * time later, so only the characters whose time has passed may go out. */
		u64	now_us = os_now_us();
		u64	allowed;

		if (line->tx_start_us == 0)
			line->tx_start_us = now_us;
		allowed = (now_us - line->tx_start_us) / line->pace_char_us;
		if (allowed <= off)
			return true;
		want = MIN(want, (u32)(allowed - off));
	}
	sent = os_serial_write(line->fd, reply.buf + off, want);
	if (sent < 0)
	{
		if (os_retry())
			return true;
		serial_rts_abort(&line->rts);
		return false;
	}
	net_obs_bytes(line->obs, NET_FRAME_SENT, (u32)sent);
	if (off + (u32)sent >= reply.len)
		line->tx_start_us = 0;
	if (!manual)
	{
		if (off + (u32)sent >= reply.len)
			net_link_conn_reset(line->conn);
		proto->reply_sent(line->actx, line->conn, (u32)sent);
		return true;
	}
	line->tx_held += (u32)sent;
	if (off + (u32)sent >= reply.len)
	{
		serial_rts_sent(&line->rts, reply.len);
		if (serial_rts_advance(&line->rts) == RTS_IDLE)
		{
			net_link_conn_reset(line->conn);
			proto->reply_sent(line->actx, line->conn, reply.len - reply.sent);
			line->tx_held = 0;
		}
	}
	return true;
}

/* When the character after the ones already written is complete on the paced line. */
static inline u64
serial_pace_next_us(const net_serial_t* line, const net_reply_t* reply)
{
	return line->tx_start_us + (u64)(reply->sent + line->tx_held + 1) * line->pace_char_us;
}

static void
serial_build_poll(const net_serial_t* line, os_wait_entry_t* pfd, int* timeout, u64 now_ms)
{
	const net_proto_t*	proto = line->proto;
	net_reply_t		reply;
	u64			deadline;

	*timeout = 1000;
	*pfd = (os_wait_entry_t){ .fd = line->fd, .events = 0 };

	if (line->obs &&
	    line->obs->link.restart.down)
	{
		/* Down after a restart fault: only the end of the down time matters, input is discarded. */
		pfd->events = OS_WAIT_IN;
		net_link_down_timeout(&line->obs->link, now_ms, timeout);
		return;
	}

	if (proto->reply(line->actx, line->conn, &reply))
	{
		net_link_view(line->conn, &reply);
		if (reply.due_ms > now_ms)
			*timeout = (int)(reply.due_ms - now_ms);
		else if (serial_rts_poll_ms(&line->rts) > 0)
			*timeout = serial_rts_poll_ms(&line->rts);	/* turnaround: wait for its deadline */
		else if (line->pace_char_us != 0 &&
			 line->tx_start_us != 0 &&
			 serial_pace_next_us(line, &reply) > os_now_us())
			*timeout = (int)((serial_pace_next_us(line, &reply) - os_now_us() + 999) / 1000);
		else
		{
			pfd->events |= OS_WAIT_OUT;
			*timeout = 0;
		}
		return;
	}
	if (proto->busy(line->actx, line->conn))
	{
		/* Keep reading (and dropping) while the remote answers. */
		if (!line->conn->read_closed)
			pfd->events |= OS_WAIT_IN;
	}
	else if (line->conn->read_closed)
	{
		*timeout = 0;
		return;
	}
	else
		pfd->events |= OS_WAIT_IN;
	deadline = proto->deadline(line->actx, line->conn, now_ms);
	if (deadline == 0)
		return;
	*timeout = deadline <= now_ms ? 0 : MIN(*timeout, (int)(deadline - now_ms));
}

s32
net_serial_step(net_serial_t* line, s32 max_wait_ms)
{
	const net_proto_t*	proto = line->proto;
	os_wait_entry_t		pfd = { 0 };
	int			timeout = 0;
	u32			revents;
	u64			now_ms = os_now_ms();
	bool			down;

	if (net_link_reopen_due(line->obs ? &line->obs->link : NULL, now_ms))
	{
		net_link_reopened(&line->obs->link);
		LOG_INFO("%s: restarted: reading the line again", proto->name);
	}
	down = line->obs && line->obs->link.restart.down;
	/* Timers first: a gap that ended while nothing waited is handled before the wait. */
	if (!down)
		proto->tick(line->actx, line->conn, now_ms, os_now_us());
	serial_build_poll(line, &pfd, &timeout, now_ms);
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(line->obs, &pfd, 1, timeout) < 0)
	{
		if (os_interrupted() ||
		    net_poll_gathering(line->obs))
			return STEP_CONTINUE;	/* the caller re-checks stop */
		LOG_WARN("%s: poll failed: %s", proto->name, os_last_error_text());
		return STEP_ERROR;
	}
	revents = pfd.revents;
	if (revents & (OS_WAIT_ERR | OS_WAIT_INVAL))
		return STEP_DONE;
	now_ms = os_now_ms();
	if (down)
	{
		u8 sink[NET_SERIAL_RECV_MAX];

		if (revents & OS_WAIT_IN)
		{
			s64 got = os_serial_read(line->fd, sink, sizeof(sink));

			if (got == 0 ||
			    (got < 0 && !os_retry()))
				line->conn->read_closed = true;
		}
		if (revents & OS_WAIT_HUP)
		{
			net_serial_close(line);
			return STEP_DONE;
		}
		return STEP_CONTINUE;
	}

	/*
	 * The wait hook has stepped the remotes: a forwarded reply is queued now. Input that is
	 * waiting is read before its adapter's timers run (a gap must not fire under bytes already
	 * in the fd), so tick first only when there is none.
	 */
	if (!(revents & OS_WAIT_IN))
		proto->tick(line->actx, line->conn, now_ms, os_now_us());
	if ((revents & OS_WAIT_OUT) &&
	    !serial_write(line))
		return STEP_DONE;
	if (line->obs &&
	    line->obs->link.restart.down)
		return STEP_CONTINUE;	/* a restart fault fired in the write: the line is silent now */
	if (revents & OS_WAIT_IN)
		serial_read(line, now_ms, os_now_us());
	proto->tick(line->actx, line->conn, now_ms, os_now_us());
	if (revents & OS_WAIT_HUP)
	{
		/* Whatever was left is processed (and recorded), but its reply and any upstream request go. */
		if (!line->conn->read_closed)
		{
			line->conn->read_closed = true;
			proto->eof(line->actx, line->conn, now_ms);
		}
		net_serial_close(line);
		return STEP_DONE;
	}
	if (line->conn->read_closed &&
	    !proto->busy(line->actx, line->conn))
		return STEP_DONE;
	return STEP_CONTINUE;
}
