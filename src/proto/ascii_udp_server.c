/**
 * @file
 * @brief Modbus ASCII over UDP: one frame per datagram.
 */
#define _GNU_SOURCE
#include "proto/ascii_udp_server.h"
#include "modbus/pdu.h"
#include "modbus/ascii.h"
#include "proto/proto_common.h"
#include "proto/udp_core.h"
#include "net/net_obs.h"
#include "net/net_udp.h"
#include "net/net_udp_dgram.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

_Static_assert(MODBUS_ASCII_MAX_FRAME <= NET_UDP_MAX_DATAGRAM, "a frame must fit a datagram");

/** @brief Encodes a response PDU into a frame for `peer`, `decision` permitting; false when nothing is sent. */
static bool
build_reply(ascii_udp_server_t* server, const net_udp_peer_t* peer, u8 addr, const u8* resp, u32 resp_len,
	    const fault_decision_t* decision, u64 now_ms, net_dgram_reply_t* reply)
{
	u8*	out = server->out;
	u32	out_size;

	if (decision->drop)
		return false;
	out_size = modbus_ascii_encode(out, addr, resp, resp_len);
	if (out_size == 0)
		return false;
	/* A checksum fault only damages the emitted LRC; the PDU stays intact. */
	if (decision->corrupt == FAULT_CORRUPT_CHECKSUM)
		modbus_ascii_corrupt_lrc(out, out_size);
	out_size = net_frame_trace(server->core.options.obs, NET_FRAME_SENT, peer->text, out, out_size,
				  MODBUS_ASCII_MAX_FRAME);
	if (out_size == 0)
		return false;
	*reply = (net_dgram_reply_t){ .buf = out, .len = out_size, .due_ms = now_ms + decision->delay_ms };
	return true;
}

/**
 * @brief One datagram is exactly one complete frame ':'...CR LF: no reassembly, so a missing
 *        terminator, trailing bytes or a second frame make it malformed.
 */
static bool
ascii_datagram(void* actx, const net_udp_peer_t* peer, u8* buf, u32 len, u64 now_ms,
		 net_dgram_reply_t* reply)
{
	ascii_udp_server_t*	server   = actx;
	u8			decoded[MODBUS_MAX_PDU + 2];
	u8			addr     = 0;
	const u8*		pdu      = NULL;
	u32			pdu_len  = 0;
	u32			scan_len = 0;
	u8			resp[MODBUS_MAX_PDU];
	u32			resp_len;
	net_forward_t*		slot;
	bool			free_slot;
	device_t*		dev;
	fault_decision_t	decision = { 0 };

	len = net_frame_trace(server->core.options.obs, NET_FRAME_RECEIVED, peer->text, buf, len,
			      MODBUS_ASCII_MAX_FRAME);
	if (len == 0)
		return false;
	if (modbus_ascii_scan(buf, len, &scan_len) != MODBUS_ASCII_SCAN_FRAME ||
	    scan_len != len ||
	    !modbus_ascii_decode(buf, len, decoded, &addr, &pdu, &pdu_len))
	{
		LOG_DEBUG("ascii-udp %s sent a malformed datagram (%u bytes), ignored", peer->text, len);
		net_record_comm_error(server->core.options.obs, server->core.options.devices, server->core.options.device_count);
		return false;
	}
	dev = addr ? net_find_device(server->core.options.devices, server->core.options.device_count, addr, true) : NULL;
	if (!dev)
	{
		/* broadcast or unknown unit: no response, no request processing; never reaches a device */
		net_obs_request(server->core.options.obs, peer->text, NULL, addr, pdu[0], NULL, 0, NULL);
		return false;
	}

	slot     = net_forward_table_slot(&server->core.forwards, peer);
	free_slot = slot->fwd.state == REMOTE_FORWARD_IDLE;
	resp_len = net_handle_pdu(server->core.options.obs, peer->text, dev, addr, &server->core.rng, now_ms, pdu, pdu_len,
				  resp, &decision, slot);
	if (free_slot &&
	    slot->fwd.state != REMOTE_FORWARD_IDLE)
		return false;	/* forwarded: forwards_done() sends the reply */
	return build_reply(server, peer, addr, resp, resp_len, &decision, now_ms, reply);
}

/** @brief Hands out the reply of a gateway request whose remote has answered. */
static bool
ascii_tick(void* actx, u64 now_ms, const net_udp_peer_t** peer, net_dgram_reply_t* reply)
{
	ascii_udp_server_t*	server = actx;
	net_forward_t*		slot;
	u32			next   = 0;

	while ((slot = net_forward_table_next_done(&server->core.forwards, &next, peer)))
	{
		fault_decision_t	decision = { 0 };
		u8			resp[MODBUS_MAX_PDU];
		u8			addr     = slot->unit;
		u32			resp_len = net_forward_finish(server->core.options.obs, (*peer)->text, slot, &server->core.rng,
								      now_ms, resp, &decision);

		if (build_reply(server, *peer, addr, resp, resp_len, &decision, now_ms, reply))
			return true;
	}
	return false;
}

static const net_dgram_proto_t ascii_proto = {
	.name         = "ascii-udp",
	.max_datagram = MODBUS_ASCII_MAX_FRAME,
	.datagram     = ascii_datagram,
	.deadline     = udp_core_deadline,
	.tick         = ascii_tick,
	.reset        = udp_core_reset,
};

s32
ascii_udp_server_step(ascii_udp_server_t* server, s32 max_wait_ms)
{
	return udp_core_step(&server->core, max_wait_ms);
}

void
ascii_udp_server_stop(ascii_udp_server_t* server)
{
	udp_core_stop(&server->core);
}

elk_result_t
ascii_udp_server_init(ascii_udp_server_t* server, const proto_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	return udp_core_init(&server->core, options, &ascii_proto, server, "listening on ASCII-over-UDP");
}

void
ascii_udp_server_close(ascii_udp_server_t* server)
{
	udp_core_close(&server->core, "stopped");
}
