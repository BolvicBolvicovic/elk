/**
 * @file
 * @brief Modbus RTU over UDP: one frame per datagram.
 */
#define _GNU_SOURCE
#include "proto/rtu_udp_server.h"
#include "modbus/rtu.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "net/net_udp.h"
#include "net/net_udp_dgram.h"
#include "proto/rtu_framer.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <string.h>

_Static_assert(MODBUS_RTU_MAX_FRAME <= NET_UDP_MAX_DATAGRAM, "a frame must fit a datagram");

/**
 * @brief One datagram is one complete RTU frame: anything else (bad CRC, extra bytes, several
 *        frames) is rejected whole and counted like a bad frame on rtu-tcp.
 */
static bool
rtu_datagram(void* actx, const net_udp_peer_t* peer, u8* buf, u32 len, u64 now_ms, net_dgram_reply_t* reply)
{
	rtu_udp_server_t*	server    = actx;
	rtu_framer_t*		framer    = &server->framer;
	rtu_framer_ctx_t	ctx       = {
		.devices           = server->options.devices,
		.device_count      = server->options.device_count,
		.rng               = &server->rng,
		.broadcast_execute = server->options.broadcast_execute,
		.peer              = peer->text,
		.obs               = server->options.obs,
	};
	u32			frame_len = 0;

	len = net_frame_trace(ctx.obs, NET_FRAME_RECEIVED, peer->text, buf, len, MODBUS_RTU_MAX_FRAME);
	if (len == 0)
		return false;
	if (modbus_rtu_next_frame(buf, len, &frame_len) != MODBUS_RTU_FRAME_FOUND ||
	    frame_len != len)
	{
		LOG_DEBUG("UDP %s sent a malformed RTU datagram (%u bytes), ignored", peer->text, len);
		if (len >= 4)
			net_record_comm_error(ctx.obs, ctx.devices, ctx.device_count);
		else
			net_obs_rejected(ctx.obs);
		return false;
	}

	pending_response_clear(&framer->pending);
	rtu_framer_handle_frame(framer, &ctx, now_ms, buf, len, net_forward_table_slot(&server->forwards, peer));
	if (!framer->pending.active)
		return false;
	*reply = (net_dgram_reply_t){ .buf = framer->pending.buf, .len = framer->pending.len,
				      .due_ms = framer->pending.due_ms };
	return true;
}

static u64
rtu_deadline(void* actx, u64 now_ms)
{
	rtu_udp_server_t*	server  = actx;
	int		timeout = 1000;

	net_forward_table_poll_timeout(&server->forwards, &timeout);
	return timeout == 0 ? now_ms : 0;
}

/** @brief Hands out the reply of a gateway request whose remote has answered. */
static bool
rtu_tick(void* actx, u64 now_ms, const net_udp_peer_t** peer, net_dgram_reply_t* reply)
{
	rtu_udp_server_t*	server = actx;
	rtu_framer_t*		framer = &server->framer;
	net_forward_t*		slot;
	u32			next   = 0;

	while ((slot = net_forward_table_next_done(&server->forwards, &next, peer)))
	{
		rtu_framer_ctx_t	ctx = {
			.devices           = server->options.devices,
			.device_count      = server->options.device_count,
			.rng               = &server->rng,
			.broadcast_execute = server->options.broadcast_execute,
			.peer              = (*peer)->text,
			.obs               = server->options.obs,
		};

		pending_response_clear(&framer->pending);
		rtu_framer_forward_done(framer, &ctx, now_ms, slot);
		if (!framer->pending.active)
			continue;
		*reply = (net_dgram_reply_t){ .buf = framer->pending.buf, .len = framer->pending.len,
					      .due_ms = framer->pending.due_ms };
		return true;
	}
	return false;
}

/** @brief The endpoint restarts: the gateway requests in flight are abandoned. */
static void
rtu_reset(void* actx)
{
	rtu_udp_server_t*	server = actx;

	net_forward_table_cancel(&server->forwards);
}

static const net_dgram_proto_t rtu_proto = {
	.name         = "rtu-udp",
	.max_datagram = MODBUS_RTU_MAX_FRAME,
	.datagram     = rtu_datagram,
	.deadline     = rtu_deadline,
	.tick         = rtu_tick,
	.reset        = rtu_reset,
};

s32
rtu_udp_server_step(rtu_udp_server_t* server, s32 max_wait_ms)
{
	if (net_stop_requested(server->options.obs, server->stop))
		return ELK_STEP_DONE;
	return net_dgram_step(&server->dgram, max_wait_ms);
}

void
rtu_udp_server_stop(rtu_udp_server_t* server)
{
	server->stop = 1;
}

elk_result_t
rtu_udp_server_init(rtu_udp_server_t* server, const rtu_udp_server_options_t* options)
{
	memset(server, 0, sizeof(*server));
	server->options = *options;
	rtu_framer_init(&server->framer);
	net_dgram_init(&server->dgram, &rtu_proto, server, options->obs);
	rng_seed(&server->rng, options->seed);
	if (net_dgram_open(&server->dgram, options->bind_address, options->port) < 0)
		return ELK_ERR_LISTEN;

	LOG_INFO("RTU-over-UDP listening on %s:%u (%u device%s). Ctrl-C to stop.", options->bind_address,
		 options->port, options->device_count, options->device_count == 1 ? "" : "s");
	return ELK_OK;
}

void
rtu_udp_server_close(rtu_udp_server_t* server)
{
	bool was_open = net_dgram_is_open(&server->dgram);

	net_forward_table_cancel(&server->forwards);
	net_dgram_close(&server->dgram);
	if (was_open)
		LOG_INFO("RTU-over-UDP stopped");
}

elk_result_t
rtu_udp_server_run(rtu_udp_server_t* server, const rtu_udp_server_options_t* options)
{
	elk_result_t	rc = rtu_udp_server_init(server, options);
	s32		step;

	if (rc != ELK_OK)
		return rc;
	while ((step = rtu_udp_server_step(server, -1)) == ELK_STEP_CONTINUE)
		;
	rtu_udp_server_close(server);
	return step == ELK_STEP_ERROR ? ELK_ERR_IO : ELK_OK;
}
