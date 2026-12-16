/**
 * @file
 * @brief The calls the UDP servers share (see proto/udp_core.h).
 */
#include "util/step.h"
#include "proto/udp_core.h"
#include "net/net_obs.h"
#include "util/log.h"
#include <string.h>

elk_result_t
udp_core_init(udp_core_t* core, const proto_server_options_t* options, const net_dgram_proto_t* proto,
	      void* actx, const char* listening)
{
	memset(core, 0, sizeof(*core));
	core->options = *options;
	net_dgram_init(&core->dgram, proto, actx, options->obs);
	rng_seed(&core->rng, options->seed);
	if (net_dgram_open(&core->dgram, options->address, options->port) < 0)
		return ELK_ERR_LISTEN;

	LOG_INFO("%s %s:%u (%u device%s). Ctrl-C to stop.", listening, options->address, options->port,
		 options->device_count, options->device_count == 1 ? "" : "s");
	return ELK_OK;
}

s32
udp_core_step(udp_core_t* core, s32 max_wait_ms)
{
	if (net_stop_requested(core->options.obs, core->stop))
		return STEP_DONE;
	return net_dgram_step(&core->dgram, max_wait_ms);
}

void
udp_core_stop(udp_core_t* core)
{
	core->stop = 1;
}

void
udp_core_close(udp_core_t* core, const char* stopped)
{
	bool was_open = net_dgram_is_open(&core->dgram);

	net_forward_table_cancel(&core->forwards);
	net_dgram_close(&core->dgram);
	if (was_open)
		LOG_INFO("%s", stopped);
}

u64
udp_core_deadline(void* actx, u64 now_ms)
{
	udp_core_t*	core    = actx;
	int		timeout = 1000;

	net_forward_table_poll_timeout(&core->forwards, &timeout);
	return timeout == 0 ? now_ms : 0;
}

void
udp_core_reset(void* actx)
{
	udp_core_t*	core = actx;

	net_forward_table_cancel(&core->forwards);
}
