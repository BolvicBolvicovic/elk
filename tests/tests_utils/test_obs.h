/** @file
 *  @brief Test helpers for suites that drive a net_obs_t directly.
 */
#pragma once

#include "net/net_obs.h"
#include "device/device.h"

/* The protocol section of the test's obs, as the endpoint owns it: one per suite (a static, like the obs). */
static net_obs_modbus_t g_modbus;

static s32
obs_init(net_obs_t* obs, const char* transport, device_t** devs, u32 count, const char* bind, u16 port)
{
	s32 rc = net_obs_init(obs, transport, bind, port);

	net_obs_modbus_attach(obs, &g_modbus, devs, count);
	return rc;
}

/* DEFER callback; net_obs_t holds the connection buffers (over 100 KB), so the tests keep it static, off the stack. */
static void
obs_close(void* obs)
{
	net_obs_close(obs);
}
