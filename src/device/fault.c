/**
 * @file
 * @brief Fault decisions: percent dice, schedules and the combined per-request decision.
 */
#include "device/fault.h"
#include <stddef.h>
#include <string.h>

const char* const FAULT_KIND_NAMES[FAULT_KIND_COUNT] = {
	[FAULT_DELAY]             = "delay",
	[FAULT_DROP]              = "drop",
	[FAULT_EXCEPTION]         = "exception",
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
fault_check(fault_kind_t kind, const fault_t* fault, bool tcp_like, bool mbap)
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
	case FAULT_EXCEPTION:
	{
		if (fault->exception_code < FAULT_MIN_EXCEPTION ||
		    fault->exception_code > FAULT_MAX_EXCEPTION)
			return "code must be 1-11";
		if (fault->exception_code == 9)
			return "code 9 is reserved";
	} break;
	case FAULT_CORRUPT:
	{
		if (fault->corrupt_mode == FAULT_CORRUPT_CHECKSUM &&
		    mbap)
			return "corrupt mode checksum is not valid in this mode (MBAP frames have no checksum)";
	} break;
	case FAULT_DISCONNECT:
	{
		if (!tcp_like)
			return "disconnect is not valid in this mode (TCP-like transports only)";
	} break;
	default: {} break;
	}
	return NULL;
}

static inline u64
hash_u32(u64 hash, u32 value)
{
	for (u32 i = 0; i < 4; i++)
	{
		hash ^= (u8)(value >> (i * 8));
		hash *= 1099511628211ULL; /* FNV-1a 64-bit prime */
	}
	return hash;
}

u64
fault_schedule_hash(const fault_t* fault)
{
	u64	hash = 14695981039346656037ULL; /* FNV-1a 64-bit offset basis */

	hash = hash_u32(hash, fault->schedule_count);
	for (u32 i = 0; i < fault->schedule_count; i++)
	{
		hash = hash_u32(hash, fault->schedule[i].after_ms);
		hash = hash_u32(hash, fault->schedule[i].count);
	}
	return hash ? hash : 1;
}

void
fault_set_install(fault_set_t* set, fault_runtime_t* runtime, fault_kind_t kind,
		  const fault_t* fault)
{
	set->by_kind[kind]      = *fault;
	set->present           |= FAULT_BIT(kind);
	runtime->by_kind[kind]  = (fault_schedule_state_t){ 0 };
}

bool
fault_set_remove(fault_set_t* set, fault_runtime_t* runtime, fault_kind_t kind)
{
	if ((set->present & FAULT_BIT(kind)) == 0)
		return false;
	set->present &= (u8)~FAULT_BIT(kind);
	memset(&set->by_kind[kind], 0, sizeof(set->by_kind[kind]));
	runtime->by_kind[kind] = (fault_schedule_state_t){ 0 };
	return true;
}

static inline void
schedule_advance(fault_schedule_state_t* state, const fault_t* fault, u64 from_ms)
{
	state->step++;
	state->remaining = 0;
	if (state->step < fault->schedule_count)
		state->next_at_ms = from_ms + fault->schedule[state->step].after_ms;
}

static bool
schedule_fires(const fault_t* fault, fault_schedule_state_t* state, u64 now_ms, u64 start_ms)
{
	if (state->schedule_id != fault->schedule_id ||
	    state->source != fault->source ||
	    state->origin_ms != fault->origin_ms)
	{
		state->schedule_id = fault->schedule_id;
		state->source      = fault->source;
		state->origin_ms   = fault->origin_ms;
		if (fault->source != 0)
			start_ms = fault->origin_ms;
		state->step        = 0;
		state->remaining   = 0;
		state->next_at_ms  = start_ms;
		if (fault->schedule_count > 0)
			state->next_at_ms += fault->schedule[0].after_ms;
	}
	if (fault->schedule_id == 0)
		return false;
	if (state->remaining > 0)
	{
		state->remaining--;
		if (state->remaining == 0)
			schedule_advance(state, fault, now_ms);
		return true;
	}
	while (state->step < fault->schedule_count && now_ms >= state->next_at_ms)
	{
		if (fault->schedule[state->step].count == 0)
		{
			schedule_advance(state, fault, now_ms);
			continue;
		}
		state->remaining = fault->schedule[state->step].count;
		state->remaining--;
		if (state->remaining == 0)
			schedule_advance(state, fault, now_ms);
		return true;
	}
	return false;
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
		fault_schedule_state_t*	state = &runtime->by_kind[i];

		if ((set->present & FAULT_BIT(i)) == 0)
		{
			if (state->schedule_id != 0)
				*state = (fault_schedule_state_t){ 0 };
			continue;
		}
		if (fault->schedule_id == 0)
		{
			if (state->schedule_id != 0)
				*state = (fault_schedule_state_t){ 0 };
			fired[i] = rng_percent(rng, fault->percent);
			continue;
		}
		fired[i] = schedule_fires(fault, state, now_ms, start_ms);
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
	if (fired[FAULT_EXCEPTION])
		decision.exception_code = set->by_kind[FAULT_EXCEPTION].exception_code;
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
