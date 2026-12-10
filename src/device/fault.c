/**
 * @file
 * @brief Fault decisions: percent dice, schedules and the combined per-request decision.
 */
#include "device/fault.h"
#include "device/device.h"
#include "util/function_code.h"
#include "util/log.h"
#include "util/trigger.h"
#include <stddef.h>
#include <string.h>

const char* const FAULT_KIND_NAMES[FAULT_KIND_COUNT] = {
	[FAULT_DELAY]             = "delay",
	[FAULT_DROP]              = "drop",
	[FAULT_ERROR]             = "error",
	[FAULT_CORRUPT]           = "corrupt",
	[FAULT_DISCONNECT]        = "disconnect",
	[FAULT_RESTART]           = "restart",
	[FAULT_SENSOR_DISCONNECT] = "sensor-disconnect",
};

const char*
fault_kind_name(fault_kind_t kind)
{
	return (unsigned)kind < FAULT_KIND_COUNT ? FAULT_KIND_NAMES[kind] : "";
}

const char* const FAULT_CORRUPT_MODE_NAMES[FAULT_CORRUPT_MODE_COUNT] = {
	[FAULT_CORRUPT_NONE]     = NULL,
	[FAULT_CORRUPT_PDU]      = "pdu",
	[FAULT_CORRUPT_REGISTER] = "register",
	[FAULT_CORRUPT_CHECKSUM] = "checksum",
};

const char*
fault_corrupt_mode_name(fault_corrupt_mode_t mode)
{
	return (unsigned)mode < FAULT_CORRUPT_MODE_COUNT && FAULT_CORRUPT_MODE_NAMES[mode] ?
	       FAULT_CORRUPT_MODE_NAMES[mode] : "pdu";
}

const char*
fault_check(fault_kind_t kind, const fault_t* fault, bool tcp_like, bool mbap, bool endpoint)
{
	if (fault->percent > 100)
		return "percent must be 0-100";
	switch (kind)
	{
	case FAULT_DELAY:
	{
		if (fault->delay_ms < FAULT_MIN_DELAY_MS ||
		    fault->delay_ms > FAULT_MAX_DELAY_MS)
			return "delay_ms must be 1-60000";
	} break;
	case FAULT_ERROR:
	{
		if (fault->error_code != 0 &&
		    (fault->error_code < FAULT_MIN_EXCEPTION ||
		     fault->error_code > FAULT_MAX_EXCEPTION))
			return "code must be 1-11";
		if (fault->error_code == 9)
			return "code 9 is reserved";
	} break;
	case FAULT_CORRUPT:
	{
		if (fault->corrupt_mode == FAULT_CORRUPT_CHECKSUM &&
		    mbap)
			return "corrupt mode checksum is not valid for this transport (MBAP frames have no checksum)";
	} break;
	case FAULT_DISCONNECT:
	{
		if (!tcp_like)
			return "disconnect is not valid for this transport (TCP-like transports only)";
	} break;
	case FAULT_RESTART:
	{
		if (fault->delay_ms != 0 &&
		    !endpoint)
			return "delay_ms is only valid for the restart of an endpoint";
		if (fault->delay_ms > FAULT_MAX_DELAY_MS)
			return "delay_ms must be 0-60000";
	} break;
	default: {} break;
	}
	return NULL;
}

void
fault_set_install(fault_set_t* set, fault_runtime_t* runtime, fault_kind_t kind,
		  const fault_t* fault)
{
	set->by_kind[kind]      = *fault;
	set->present           |= FAULT_BIT(kind);
	runtime->by_kind[kind]  = (trigger_state_t){ 0 };
}

bool
fault_set_remove(fault_set_t* set, fault_runtime_t* runtime, fault_kind_t kind)
{
	if ((set->present & FAULT_BIT(kind)) == 0)
		return false;
	set->present &= (u8)~FAULT_BIT(kind);
	memset(&set->by_kind[kind], 0, sizeof(set->by_kind[kind]));
	runtime->by_kind[kind] = (trigger_state_t){ 0 };
	return true;
}

fault_decision_t
fault_decide_at(const fault_set_t* set, rng_t* rng, fault_runtime_t* runtime,
		u64 now_ms, u64 start_ms)
{
	fault_decision_t	decision = { 0 };
	bool			fired[FAULT_KIND_COUNT] = { 0 };

	for (u32 i = 0; i < FAULT_KIND_COUNT; i++)
	{
		const fault_t*		fault = &set->by_kind[i];
		trigger_state_t*	state = &runtime->by_kind[i];

		if ((set->present & FAULT_BIT(i)) == 0)
		{
			if (state->schedule_id != 0)
				*state = (trigger_state_t){ 0 };
			continue;
		}
		fired[i] = trigger_fires(rng, fault->percent,
					 &(trigger_schedule_t){ fault->schedule_id, fault->source,
								fault->origin_ms, fault->schedule_count,
								fault->schedule },
					 state, now_ms, start_ms);
	}

	decision.disconnect        = fired[FAULT_DISCONNECT];
	decision.restart           = fired[FAULT_RESTART];
	decision.sensor_disconnect = fired[FAULT_SENSOR_DISCONNECT];
	decision.drop              = fired[FAULT_DROP] || decision.disconnect;
	if (fired[FAULT_CORRUPT])
	{
		decision.corrupt = set->by_kind[FAULT_CORRUPT].corrupt_mode;
		if (decision.corrupt == FAULT_CORRUPT_NONE)
			decision.corrupt = FAULT_CORRUPT_PDU;
	}
	if (fired[FAULT_ERROR])
		/* The Modbus mapping of the error fault: its code, else Server Device Failure. */
		decision.exception_code = set->by_kind[FAULT_ERROR].error_code != 0 ?
					  set->by_kind[FAULT_ERROR].error_code : FAULT_DEFAULT_EXCEPTION;
	for (u32 i = 0; i < FAULT_KIND_COUNT; i++)
	{
		if (!fired[i])
			continue;
		decision.delay_ms += set->by_kind[i].delay_ms;
		if (decision.delay_ms > FAULT_MAX_DELAY_MS)
			decision.delay_ms = FAULT_MAX_DELAY_MS;
	}
	return decision;
}

const char* const FAULT_TARGET_KIND_NAMES[FAULT_TARGET_COUNT] = {
	[FAULT_TARGET_DEVICE] = "device",
	[FAULT_TARGET_POINT]  = "point",
};

const char*
fault_target_kind_name(fault_target_kind_t kind)
{
	return (unsigned)kind < FAULT_TARGET_COUNT ? FAULT_TARGET_KIND_NAMES[kind] : "";
}

const char*
fault_custom_check(const fault_custom_t* fault)
{
	u32 len = 0;

	if (fault == NULL)
		return "custom fault is missing";
	while (len < FAULT_CUSTOM_NAME_MAX && fault->name[len] != '\0')
		len++;
	if (len == 0)
		return "custom fault name must not be empty";
	if (len == FAULT_CUSTOM_NAME_MAX)
		return "custom fault name must be at most 31 characters";
	for (u32 i = 0; i < len; i++)
	{
		char c = fault->name[i];

		if (!((c >= 'a' && c <= 'z') ||
		      (c >= 'A' && c <= 'Z') ||
		      (c >= '0' && c <= '9') ||
		      c == '_' ||
		      c == '-'))
			return "custom fault name may only contain letters, digits, '_' and '-'";
	}
	if (fault->fn == NULL)
		return "a custom fault needs a handler";
	if (fault->percent > 100)
		return "percent must be 0-100";
	if (fault->schedule_count > TRIGGER_MAX_STEPS)
		return "schedule has too many steps";
	if (fault->every != 0 &&
	    fault->schedule_count != 0)
		return "use only one trigger: every or schedule";
	if ((fault->every != 0 ||
	     fault->schedule_count != 0) &&
	    fault->percent != 100)
		return "use only one trigger: percent, schedule or every";
	if (fault->every != 0)
	{
		if (fault->every < FAULT_MIN_EVERY ||
		    fault->every > FAULT_MAX_EVERY)
			return "every must be 2-65535";
		if (fault->fire < 1 ||
		    fault->fire >= fault->every)
			return "fire must be 1 to every-1";
	}
	if (fault->fc_count > FAULT_MAX_FCS)
		return "too many function codes";
	for (u32 i = 0; i < fault->fc_count; i++)
	{
		if (fault->fcs[i] < 1 ||
		    fault->fcs[i] > 127)
			return "function code must be 1-127";
	}
	if (fault->address_filter &&
	    fault->address_first > fault->address_last)
		return "address range must not be reversed";
	switch (fault->target.kind)
	{
	case FAULT_TARGET_DEVICE: {} break;
	case FAULT_TARGET_POINT:
	{
		if (fault->address_filter)
			return "an address filter needs a device target";
		if (fault->target.space >= SPACE_COUNT)
			return "unknown point space";
		if (fault->target.address >= ADDRESS_SPACE_SIZE)
			return "point address must be 0-65535";
	} break;
	case FAULT_TARGET_COUNT:
	default: { return "unknown target kind"; } break;
	}
	return NULL;
}

/* The table a function code works on; SPACE_COUNT when it has none. */
static inline u8
request_space(u8 fc)
{
	switch (fc)
	{
	case FC_READ_COILS:
	case FC_WRITE_SINGLE_COIL:
	case FC_WRITE_MULTIPLE_COILS: { return SPACE_COIL; } break;
	case FC_READ_DISCRETE_INPUTS: { return SPACE_DISCRETE; } break;
	case FC_READ_HOLDING_REGISTERS:
	case FC_WRITE_SINGLE_REGISTER:
	case FC_WRITE_MULTIPLE_REGISTERS:
	case FC_MASK_WRITE_REGISTER:
	case FC_READ_WRITE_MULTIPLE_REGISTERS: { return SPACE_HOLDING; } break;
	case FC_READ_INPUT_REGISTERS: { return SPACE_INPUT; } break;
	default: { return SPACE_COUNT; } break;
	}
}

fault_request_t
fault_request_describe(const u8* req, u32 req_len)
{
	fault_request_t	out = { 0 };

	if (req == NULL ||
	    req_len == 0)
		return out;
	out.fc    = req[0];
	out.space = request_space(out.fc);
	if (out.space == SPACE_COUNT ||
	    req_len < 3)
		return out;
	out.address = (u32)req[1] << 8 | req[2];
	switch (out.fc)
	{
	case FC_READ_COILS:
	case FC_READ_DISCRETE_INPUTS:
	case FC_READ_HOLDING_REGISTERS:
	case FC_READ_INPUT_REGISTERS:
	case FC_WRITE_MULTIPLE_COILS:
	case FC_WRITE_MULTIPLE_REGISTERS:
	case FC_READ_WRITE_MULTIPLE_REGISTERS:
	{
		if (req_len >= 5)
			out.count = (u32)req[3] << 8 | req[4];
		if (out.fc == FC_READ_WRITE_MULTIPLE_REGISTERS &&
		    req_len >= 9)
		{
			out.address2 = (u32)req[5] << 8 | req[6];
			out.count2   = (u32)req[7] << 8 | req[8];
		}
	} break;
	default: { out.count = 1; } break;	/* write single coil/register, mask write */
	}
	out.has_range = out.count > 0;
	return out;
}

static inline bool
overlaps(u32 first, u32 count, u32 other_first, u32 other_count)
{
	return count > 0 &&
	       other_count > 0 &&
	       first < other_first + other_count &&
	       other_first < first + count;
}

bool
fault_custom_matches(const fault_custom_t* fault, const fault_request_t* request)
{
	if (fault == NULL ||
	    request == NULL)
		return false;
	if (fault->fc_count > 0)
	{
		bool found = false;

		for (u32 i = 0; request->fc != 0 && i < fault->fc_count; i++)
			found = found || fault->fcs[i] == request->fc;
		if (!found)
			return false;
	}
	switch (fault->target.kind)
	{
	case FAULT_TARGET_DEVICE:
	{
		u32 first = fault->address_first;
		u32 count = (u32)fault->address_last - fault->address_first + 1;

		if (!fault->address_filter)
			return true;
		return request->has_range &&
		       (overlaps(request->address, request->count, first, count) ||
			overlaps(request->address2, request->count2, first, count));
	} break;
	case FAULT_TARGET_POINT:
	{
		return request->has_range &&
		       request->space == fault->target.space &&
		       (overlaps(request->address, request->count, fault->target.address, fault->target.width) ||
			overlaps(request->address2, request->count2, fault->target.address, fault->target.width));
	} break;
	case FAULT_TARGET_COUNT:
	default: { return false; } break;
	}
}

bool
fault_set_install_custom(fault_custom_set_t* set, fault_runtime_t* runtime, const fault_custom_t* fault)
{
	u32		slot;
	fault_custom_t	entry;

	if (set == NULL ||
	    runtime == NULL ||
	    fault == NULL)
		return false;
	slot  = set->count;
	entry = *fault;
	for (u32 i = 0; i < set->count; i++)
	{
		if (strncmp(set->faults[i].name, fault->name, FAULT_CUSTOM_NAME_MAX) == 0)
		{
			slot = i;
			break;
		}
	}
	if (slot == FAULT_MAX_CUSTOM)
		return false;
	entry.schedule_id = 0;
	if (entry.schedule_count > 0)
	{
		entry.schedule_id = trigger_schedule_hash(entry.schedule_count, entry.schedule);
	}
	set->faults[slot]     = entry;
	runtime->custom[slot] = (fault_custom_state_t){ 0 };
	if (slot == set->count)
		set->count++;
	return true;
}

bool
fault_set_remove_custom(fault_custom_set_t* set, fault_runtime_t* runtime, const char* name)
{
	if (set == NULL ||
	    runtime == NULL ||
	    name == NULL)
		return false;
	for (u32 i = 0; i < set->count; i++)
	{
		if (strncmp(set->faults[i].name, name, FAULT_CUSTOM_NAME_MAX) != 0)
			continue;
		for (u32 j = i; j + 1 < set->count; j++)
		{
			set->faults[j]     = set->faults[j + 1];
			runtime->custom[j] = runtime->custom[j + 1];
		}
		set->count--;
		set->faults[set->count]     = (fault_custom_t){ 0 };
		runtime->custom[set->count] = (fault_custom_state_t){ 0 };
		return true;
	}
	return false;
}

u8
fault_custom_run(device_t* dev, rng_t* rng, u64 now_ms, const u8* req, u32 req_len)
{
	fault_request_t	request = fault_request_describe(req, req_len);
	u8		mask    = 0;
	bool		ticked  = false;

	if (dev == NULL ||
	    rng == NULL ||
	    req == NULL ||
	    req_len == 0)
		return 0;
	dev->custom_running = true;
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		/* A copy: the handler may touch the device but not the table it is called from. */
		fault_custom_t		fault = dev->custom_faults.faults[i];
		fault_custom_state_t*	state = &dev->fault_runtime.custom[i];
		bool			fires = false;

		if (!fault_custom_matches(&fault, &request))
			continue;
		/* Handlers see the device at the request time, as the read will; the tick in
		 * modbus_handle_pdu() at the same time is then a no-op for time-driven points. */
		if (!ticked)
		{
			device_tick(dev, now_ms);
			ticked = true;
		}
		if (fault.every != 0)
		{
			fires = state->seen % fault.every < fault.fire;
			state->seen++;
		}
		else
			fires = trigger_fires(rng, fault.percent,
					      &(trigger_schedule_t){ fault.schedule_id, 0, 0,
								     fault.schedule_count, fault.schedule },
					      &state->schedule, now_ms, dev->start_ms);
		if (fires)
			mask |= (u8)(1u << i);
		{
			bool ok = fault.fn(fault.user, dev, &fault.target, &request, fires);

			if (fires)
			{
				if (ok)
					LOG_DEBUG("custom fault %s (unit %u): handler ok", fault.name, dev->request_unit);
				else
					LOG_DEBUG("custom fault %s (unit %u): handler failed", fault.name,
						  dev->request_unit);
			}
		}
	}
	dev->custom_running = false;
	return mask;
}
