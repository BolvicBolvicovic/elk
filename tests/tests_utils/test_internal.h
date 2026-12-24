/**
 * @file
 * @brief The one door from the tests into a context: the device object behind a name, and requests
 *        sent to it in memory. Only test_internal.c includes api/elk_internal.h.
 */
#ifndef TEST_INTERNAL_H
#define TEST_INTERNAL_H

#include "elk.h"
#include "device/device.h"
#include "device/fault.h"

/* The device object behind `name`, or NULL: for tests of the modules that take one. */
device_t*	ts_device(elk_t* ctx, const char* name);

/* Runs a request PDU through the Modbus path of `device`, without an endpoint, with the dice seeded the
 * same way on every call. Returns the response length; `decision` receives the fault decision. */
u32		ts_request(elk_t* ctx, const char* device, const u8* req, u32 len, u8* resp, fault_decision_t* decision);

/* The options of a built device as elk_add_device() would take them, in the arena of the context. */
elk_result_t	ts_export_device(elk_t* ctx, const device_t* dev, const elk_remote_t* remotes, u32 remote_count,
				 elk_device_t* out);

#endif
