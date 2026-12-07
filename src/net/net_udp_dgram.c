/**
 * @file
 * @brief Generic datagram medium: wait, read burst, adapter timers and reply sending.
 */
#define _GNU_SOURCE
#include "net/net_udp_dgram.h"
#include "elk.h"
#include "net/net_link.h"
#include "net/net_obs.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

/* Applies the link faults to one reply and sends it; a corrupt reply goes out as a copy, so the
 * adapter's buffer stays as it built it. */
static void
dgram_send(net_dgram_t* dgram, const net_udp_peer_t* peer, const net_dgram_reply_t* reply, u64 now_ms)
{
	net_link_verdict_t	verdict = net_link_decide(dgram->obs ? &dgram->obs->link : NULL, now_ms);
	u8			copy[NET_UDP_MAX_DATAGRAM];
	const u8*		buf = reply->buf;
	u64			due_ms = reply->due_ms;

	if (verdict.restart)
	{
		LOG_WARN("restart fault: endpoint down");
		dgram->proto->reset(dgram->actx);
		net_udp_close(&dgram->udp);
		return;
	}
	if (verdict.drop)
		return;
	if (verdict.corrupt)
	{
		memcpy(copy, buf, reply->len);
		net_link_corrupt(&dgram->obs->link, copy, reply->len);
		buf = copy;
	}
	if (verdict.delay_ms != 0)
		due_ms = MAX(due_ms, now_ms) + verdict.delay_ms;
	(void)net_udp_send_at(&dgram->udp, peer, buf, reply->len, due_ms, now_ms);
}

/** @brief Sends the replies the adapter's timers have produced. */
static void
dgram_tick(net_dgram_t* dgram)
{
	const net_udp_peer_t*	peer;
	net_dgram_reply_t	reply;
	u64			now_ms = os_now_ms();

	while (dgram->proto->tick(dgram->actx, now_ms, &peer, &reply))
		dgram_send(dgram, peer, &reply, now_ms);
}

void
net_dgram_init(net_dgram_t* dgram, const net_dgram_proto_t* proto, void* actx, net_obs_t* obs)
{
	dgram->udp.fd = OS_SOCKET_INVALID;
	dgram->proto  = proto;
	dgram->actx   = actx;
	dgram->obs    = obs;
}

int
net_dgram_open(net_dgram_t* dgram, const char* bind_address, u16 port)
{
	int rc;

	net_bind_remember(&dgram->bind, bind_address, port);
	rc = net_udp_open(&dgram->udp, bind_address, port);

	dgram->udp.obs = dgram->obs;
	/* Port 0: a restart must come back on the port the OS gave. */
	if (rc == 0 &&
	    port == 0)
		dgram->bind.port = os_socket_port(dgram->udp.fd);
	return rc;
}

bool
net_dgram_is_open(const net_dgram_t* dgram)
{
	return os_socket_valid(dgram->udp.fd);
}

s32
net_dgram_step(net_dgram_t* dgram, s32 max_wait_ms)
{
	os_wait_entry_t	pfd     = { .fd = dgram->udp.fd, .events = OS_WAIT_IN };
	int		timeout = 1000;
	u64		now_ms  = os_now_ms();
	u64		wanted;

	if (dgram->obs &&
	    net_link_reopen_due(&dgram->obs->link, now_ms))
	{
		/* net_dgram_open() remembers its arguments: copy them first, they are the fields it writes. */
		net_bind_t bind = dgram->bind;

		if (net_dgram_open(dgram, bind.host, bind.port) == 0)
		{
			net_link_reopened(&dgram->obs->link);
			LOG_INFO("restarted: bound again on %s:%u", bind.host, bind.port);
		}
		else
		{
			net_link_reopen_failed(&dgram->obs->link, now_ms, NET_DGRAM_REOPEN_RETRY_MS);
			LOG_WARN("restart: cannot bind %s:%u again, retrying in %u ms", bind.host, bind.port,
				 NET_DGRAM_REOPEN_RETRY_MS);
		}
	}
	pfd.fd = dgram->udp.fd;
	net_udp_flush_due(&dgram->udp, now_ms);
	net_udp_poll_timeout(&dgram->udp, now_ms, &timeout);
	net_link_down_timeout(dgram->obs ? &dgram->obs->link : NULL, now_ms, &timeout);
	wanted = dgram->proto->deadline(dgram->actx, now_ms);
	if (wanted != 0)
		timeout = wanted <= now_ms ? 0 : MIN(timeout, (int)(wanted - now_ms));
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(dgram->obs, &pfd, 1, timeout) < 0)
		return ELK_STEP_CONTINUE;	/* EINTR: the caller re-checks stop */

	dgram_tick(dgram);
	net_udp_flush_due(&dgram->udp, os_now_ms());
	if (!(pfd.revents & OS_WAIT_IN))
		return ELK_STEP_CONTINUE;
	for (u32 i = 0; i < NET_UDP_MAX_BURST; i++)
	{
		u8			buf[NET_UDP_MAX_DATAGRAM];
		net_udp_peer_t		peer;
		net_dgram_reply_t	reply;
		s32			len = net_udp_recv(&dgram->udp, buf, dgram->proto->max_datagram, &peer);

		if (len == 0)
			break;
		if (len < 0)
		{
			net_obs_rejected(dgram->obs);
			continue;
		}
		net_obs_bytes(dgram->obs, NET_FRAME_RECEIVED, (u32)len);
		now_ms = os_now_ms();
		if (dgram->proto->datagram(dgram->actx, &peer, buf, (u32)len, now_ms, &reply))
			dgram_send(dgram, &peer, &reply, now_ms);
		if (!net_dgram_is_open(dgram))	/* a restart fault closed the socket */
			break;
	}
	return ELK_STEP_CONTINUE;
}

void
net_dgram_close(net_dgram_t* dgram)
{
	net_udp_close(&dgram->udp);
}
