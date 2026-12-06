/**
 * @file
 * @brief Modbus UDP server: one MBAP ADU per datagram.
 */
#define _GNU_SOURCE
#include "net/udp_server.h"
#include "modbus/pdu.h"
#include "modbus/mbap.h"
#include "net/net_common.h"
#include "net/net_obs.h"
#include "net/net_udp.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

_Static_assert(MBAP_MAX_FRAME <= NET_UDP_MAX_DATAGRAM, "a frame must fit a datagram");

/** @brief One datagram is one complete ADU: the MBAP length must account for every byte. */
static void
handle_datagram(udp_server_t* server, const net_udp_peer_t* peer, u8* buf, u32 len)
{
	mbap_header_t		header   = { 0 };
	u8			out[MBAP_MAX_FRAME];
	fault_decision_t	decision = { 0 };
	u64			now_ms   = os_now_ms();
	u32			out_len;

	len = net_frame_trace(server->options.obs, NET_FRAME_RECEIVED, peer->text, buf, len, MBAP_MAX_FRAME);
	if (len == 0)
		return;
	if (len >= MBAP_HEADER_SIZE)
		mbap_decode(buf, &header);
	if (len < MBAP_HEADER_SIZE + 1 ||
	    !mbap_is_valid(&header) ||
	    mbap_frame_size(&header) != len)
	{
		LOG_DEBUG("UDP %s sent a malformed MBAP datagram (%u bytes), ignored", peer->text, len);
		net_obs_rejected(server->options.obs);
		return;
	}

	out_len = net_mbap_respond(server->options.obs, server->options.devices, server->options.device_count,
				   &server->rng, now_ms, peer->text, &header,
				   buf + MBAP_HEADER_SIZE, out, &decision,
				   net_forward_table_slot(&server->forwards, peer));
	if (out_len == 0)
		return;
	(void)net_udp_send_at(&server->udp, peer, out, out_len, now_ms + decision.delay_ms, now_ms);
}

/** @brief Sends the replies of the gateway requests whose remote has answered. */
static void
forwards_done(udp_server_t* server)
{
	const net_udp_peer_t*	peer;
	net_forward_t*		slot;
	u32			next   = 0;
	u64			now_ms = os_now_ms();

	while ((slot = net_forward_table_next_done(&server->forwards, &next, &peer)))
	{
		fault_decision_t	decision = { 0 };
		u8			out[MBAP_MAX_FRAME];
		u32			out_len  = net_mbap_forward_finish(server->options.obs, &server->rng, now_ms,
									   peer->text, slot, out, &decision);

		if (out_len > 0)
			(void)net_udp_send_at(&server->udp, peer, out, out_len, now_ms + decision.delay_ms, now_ms);
	}
}

s32
udp_server_step(udp_server_t* server, s32 max_wait_ms)
{
	os_wait_entry_t	pfd     = { .fd = server->udp.fd, .events = OS_WAIT_IN };
	int		timeout = 1000;
	u64		now_ms  = os_now_ms();

	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;

	net_udp_flush_due(&server->udp, now_ms);
	net_udp_poll_timeout(&server->udp, now_ms, &timeout);
	net_forward_table_poll_timeout(&server->forwards, &timeout);
	if (max_wait_ms >= 0)
		timeout = MIN(timeout, max_wait_ms);
	if (net_poll(server->options.obs, &pfd, 1, timeout) < 0)
		return ELK_STEP_CONTINUE;	/* EINTR: the caller re-checks stop */

	forwards_done(server);
	net_udp_flush_due(&server->udp, os_now_ms());
	if (!(pfd.revents & OS_WAIT_IN))
		return ELK_STEP_CONTINUE;
	for (u32 i = 0; i < NET_UDP_MAX_BURST; i++)
	{
		u8		buf[MBAP_MAX_FRAME];
		net_udp_peer_t	peer;
		s32		len = net_udp_recv(&server->udp, buf, sizeof(buf), &peer);

		if (len == 0)
			break;
		if (len > 0)
			handle_datagram(server, &peer, buf, (u32)len);
		else
			net_obs_rejected(server->options.obs);
	}
	return ELK_STEP_CONTINUE;
}

void
udp_server_stop(udp_server_t* server)
{
	server->stop = 1;
}

elk_result_t
udp_server_init(udp_server_t* server, const udp_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	server->udp.fd  = OS_SOCKET_INVALID;
	rng_seed(&server->rng, options->seed);
	if (net_udp_open(&server->udp, options->bind_address, options->port) < 0)
		return ELK_ERR_LISTEN;

	LOG_INFO("listening on UDP %s:%u (%u device%s). Ctrl-C to stop.", options->bind_address,
		 options->port, options->device_count, options->device_count == 1 ? "" : "s");
	return ELK_OK;
}

void
udp_server_close(udp_server_t* server)
{
	bool was_open = os_socket_valid(server->udp.fd);

	net_forward_table_cancel(&server->forwards);
	net_udp_close(&server->udp);
	if (was_open)
		LOG_INFO("stopped");
}

elk_result_t
udp_server_run(udp_server_t* server, const udp_server_options_t* options)
{
	elk_result_t	rc = udp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = udp_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	udp_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
