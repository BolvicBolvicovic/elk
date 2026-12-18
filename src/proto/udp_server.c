/**
 * @file
 * @brief Modbus UDP server: one MBAP ADU per datagram.
 */
#define _GNU_SOURCE
#include "util/step.h"
#include "proto/udp_server.h"
#include "modbus/pdu.h"
#include "modbus/mbap.h"
#include "proto/proto_common.h"
#include "proto/udp_core.h"
#include "net/net_obs.h"
#include "net/net_udp.h"
#include "net/net_udp_dgram.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

_Static_assert(MBAP_MAX_FRAME <= NET_UDP_MAX_DATAGRAM, "a frame must fit a datagram");

/** @brief One datagram is one complete ADU: the MBAP length must account for every byte. */
static bool
udp_datagram(void* actx, const net_udp_peer_t* peer, u8* buf, u32 len, u64 now_ms, net_dgram_reply_t* reply)
{
	udp_server_t*		server   = actx;
	mbap_header_t		header   = { 0 };
	fault_decision_t	decision = { 0 };
	u32			out_size;

	len = net_frame_trace(server->core.options.obs, NET_FRAME_RECEIVED, peer->text, buf, len, MBAP_MAX_FRAME);
	if (len == 0)
		return false;
	if (len >= MBAP_HEADER_SIZE)
		mbap_decode(buf, &header);
	if (len < MBAP_HEADER_SIZE + 1 ||
	    !mbap_is_valid(&header) ||
	    mbap_frame_size(&header) != len)
	{
		LOG_DEBUG("UDP %s sent a malformed MBAP datagram (%u bytes), ignored", peer->text, len);
		net_obs_rejected(server->core.options.obs);
		return false;
	}

	out_size = net_mbap_respond(server->core.options.obs, server->core.options.devices, server->core.options.device_count,
				   &server->core.rng, now_ms, peer->text, &header,
				   buf + MBAP_HEADER_SIZE, server->out, &decision,
				   net_forward_table_slot(&server->core.forwards, peer));
	if (out_size == 0)
		return false;
	*reply = (net_dgram_reply_t){ .buf = server->out, .len = out_size, .due_ms = now_ms + decision.delay_ms };
	return true;
}

/** @brief Hands out the reply of a gateway request whose remote has answered. */
static bool
udp_tick(void* actx, u64 now_ms, const net_udp_peer_t** peer, net_dgram_reply_t* reply)
{
	udp_server_t*	server = actx;
	net_forward_t*	slot;
	u32		next   = 0;

	while ((slot = net_forward_table_next_done(&server->core.forwards, &next, peer)))
	{
		fault_decision_t	decision = { 0 };
		u32			out_size  = net_mbap_forward_finish(server->core.options.obs, &server->core.rng, now_ms,
									   (*peer)->text, slot, server->out, &decision);

		if (out_size == 0)
			continue;
		*reply = (net_dgram_reply_t){ .buf = server->out, .len = out_size, .due_ms = now_ms + decision.delay_ms };
		return true;
	}
	return false;
}

static const net_dgram_proto_t udp_proto = {
	.name         = "udp",
	.max_datagram = MBAP_MAX_FRAME,
	.datagram     = udp_datagram,
	.deadline     = udp_core_deadline,
	.tick         = udp_tick,
	.reset        = udp_core_reset,
};

s32
udp_server_step(udp_server_t* server, s32 max_wait_ms)
{
	return udp_core_step(&server->core, max_wait_ms);
}

void
udp_server_stop(udp_server_t* server)
{
	udp_core_stop(&server->core);
}

elk_result_t
udp_server_init(udp_server_t* server, const proto_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	return udp_core_init(&server->core, options, &udp_proto, server, "listening on UDP");
}

void
udp_server_close(udp_server_t* server)
{
	udp_core_close(&server->core, "stopped");
}

elk_result_t
udp_server_run(udp_server_t* server, const proto_server_options_t* options)
{
	elk_result_t	rc = udp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = udp_server_step(server, -1)) == STEP_CONTINUE)
		;
	udp_server_close(server);
	return step == STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
