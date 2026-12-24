/**
 * @file
 * @brief See test_internal.h.
 */
#include "tests/tests_utils/test_internal.h"
#include "api/elk_internal.h"
#include "modbus/pdu.h"
#include "util/rng.h"

device_t*
ts_device(elk_t* ctx, const char* name)
{
	return find_device_named(ctx, name);
}

u32
ts_request(elk_t* ctx, const char* device, const u8* req, u32 len, u8* resp, fault_decision_t* decision)
{
	rng_t	rng;

	rng_seed(&rng, 1);
	return modbus_handle_request(find_device_named(ctx, device), &rng, os_now_ms(), req, len, resp, decision);
}

elk_result_t
ts_export_device(elk_t* ctx, const device_t* dev, const elk_remote_t* remotes, u32 remote_count,
		 elk_device_t* out)
{
	return api_export_device(ctx, dev, remotes, remote_count, out);
}
