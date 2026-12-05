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

/** @brief What the schedule machinery needs of a fault: built-in or custom. */
typedef struct
{
	u64				id;
	u32				source;
	u64				origin_ms;
	u32				count;
	const fault_schedule_step_t*	steps;
} schedule_def_t;

static inline void
schedule_advance(fault_schedule_state_t* state, const schedule_def_t* def, u64 from_ms)
{
	state->step++;
	state->remaining = 0;
	if (state->step < def->count)
		state->next_at_ms = from_ms + def->steps[state->step].after_ms;
}

static bool
schedule_fires(const schedule_def_t* def, fault_schedule_state_t* state, u64 now_ms, u64 start_ms)
{
	if (state->schedule_id != def->id ||
	    state->source != def->source ||
	    state->origin_ms != def->origin_ms)
	{
		state->schedule_id = def->id;
		state->source      = def->source;
		state->origin_ms   = def->origin_ms;
		if (def->source != 0)
			start_ms = def->origin_ms;
		state->step        = 0;
		state->remaining   = 0;
		state->next_at_ms  = start_ms;
		if (def->count > 0)
			state->next_at_ms += def->steps[0].after_ms;
	}
	if (def->id == 0)
		return false;
	if (state->remaining > 0)
	{
		state->remaining--;
		if (state->remaining == 0)
			schedule_advance(state, def, now_ms);
		return true;
	}
	while (state->step < def->count && now_ms >= state->next_at_ms)
	{
		if (def->steps[state->step].count == 0)
		{
			schedule_advance(state, def, now_ms);
			continue;
		}
		state->remaining = def->steps[state->step].count;
		state->remaining--;
		if (state->remaining == 0)
			schedule_advance(state, def, now_ms);
		return true;
	}
	return false;
}

fault_decision_t
fault_decide_at(const fault_set_t* set, const fault_custom_set_t* custom, rng_t* rng,
		fault_runtime_t* runtime, u64 now_ms, u64 start_ms, const u8* req, u32 req_len)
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
		fired[i] = schedule_fires(&(schedule_def_t){ fault->schedule_id, fault->source,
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

	/* Custom faults roll last: the built-in draws above keep their order. A fault that
	 * does not match the request does not roll or advance anything. */
	for (u32 i = 0; custom != NULL && i < custom->count; i++)
	{
		const fault_custom_t*	fault = &custom->faults[i];
		fault_custom_state_t*	state = &runtime->custom[i];
		bool			fires = false;

		if (!fault_custom_matches(fault, req, req_len))
			continue;
		if (fault->every != 0)
		{
			fires = state->seen % fault->every < fault->fire;
			state->seen++;
		}
		else if (fault->schedule_id != 0)
		{
			fires = schedule_fires(&(schedule_def_t){ fault->schedule_id, 0, 0,
								  fault->schedule_count, fault->schedule },
					       &state->schedule, now_ms, start_ms);
		}
		else
			fires = rng_percent(rng, fault->percent);
		if (!fires)
			continue;
		decision.custom_fired |= (u8)(1u << i);
		for (u32 e = 0; e < fault->effect_count; e++)
		{
			const fault_effect_t* effect = &fault->effects[e];

			switch (effect->kind)
			{
			case FAULT_EFFECT_DROP: { decision.drop = true; } break;
			case FAULT_EFFECT_DELAY_MS:
			{
				decision.delay_ms += effect->a;
				if (decision.delay_ms > FAULT_MAX_DELAY_MS)
					decision.delay_ms = FAULT_MAX_DELAY_MS;
			} break;
			case FAULT_EFFECT_EXCEPTION:
			{
				if (decision.exception_code == 0)
					decision.exception_code = (u8)effect->a;
			} break;
			case FAULT_EFFECT_STALE:
			case FAULT_EFFECT_SWAP:
			case FAULT_EFFECT_SET: {} break;	/* response edits: fault_custom_apply() */
			default: {} break;
			}
		}
	}
	return decision;
}

const char* const FAULT_EFFECT_NAMES[FAULT_EFFECT_COUNT] = {
	[FAULT_EFFECT_STALE]     = "stale",
	[FAULT_EFFECT_SWAP]      = "swap",
	[FAULT_EFFECT_SET]       = "set",
	[FAULT_EFFECT_DROP]      = "drop",
	[FAULT_EFFECT_DELAY_MS]  = "delay-ms",
	[FAULT_EFFECT_EXCEPTION] = "exception",
};

const char*
fault_effect_name(fault_effect_kind_t kind)
{
	return (unsigned)kind < FAULT_EFFECT_COUNT ? FAULT_EFFECT_NAMES[kind] : "";
}

const char*
fault_custom_check(const fault_custom_t* fault)
{
	u32 len = 0;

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
	if (fault->percent > 100)
		return "percent must be 0-100";
	if (fault->schedule_count > FAULT_MAX_SCHEDULE_STEPS)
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
	if (fault->effect_count < 1)
		return "a custom fault needs at least one effect";
	if (fault->effect_count > FAULT_MAX_EFFECTS)
		return "too many effects";
	for (u32 i = 0; i < fault->effect_count; i++)
	{
		const fault_effect_t* effect = &fault->effects[i];

		switch (effect->kind)
		{
		case FAULT_EFFECT_STALE:
		case FAULT_EFFECT_DROP: {} break;
		case FAULT_EFFECT_SWAP:
		{
			if (effect->a > 65535 ||
			    effect->b > 65535)
				return "swap addresses must be 0-65535";
			if (effect->a == effect->b)
				return "swap needs two different addresses";
		} break;
		case FAULT_EFFECT_SET:
		{
			if (effect->a > 65535 ||
			    effect->b > 65535)
				return "set address and value must be 0-65535";
		} break;
		case FAULT_EFFECT_DELAY_MS:
		{
			if (effect->a < FAULT_MIN_DELAY_MS ||
			    effect->a > FAULT_MAX_DELAY_MS)
				return "delay-ms must be 1-60000";
		} break;
		case FAULT_EFFECT_EXCEPTION:
		{
			if (effect->a < FAULT_MIN_EXCEPTION ||
			    effect->a > FAULT_MAX_EXCEPTION)
				return "exception code must be 1-11";
			if (effect->a == 9)
				return "exception code 9 is reserved";
		} break;
		case FAULT_EFFECT_COUNT:
		default: { return "unknown effect"; } break;
		}
	}
	return NULL;
}

/** The address range a request touches (the read range of FC 23); false when it has none. */
static bool
request_range(const u8* req, u32 req_len, u32* start, u32* qty)
{
	if (req_len < 3)
		return false;
	*start = (u32)req[1] << 8 | req[2];
	switch (req[0])
	{
	case 1:
	case 2:
	case 3:
	case 4:
	case 15:
	case 16:
	case 23:
	{
		if (req_len < 5)
			return false;
		*qty = (u32)req[3] << 8 | req[4];
	} break;
	case 5:
	case 6:
	case 22:
	case 24: { *qty = 1; } break;
	default: { *qty = 0; } break;
	}
	return *qty > 0;
}

bool
fault_custom_matches(const fault_custom_t* fault, const u8* req, u32 req_len)
{
	if (fault->fc_count > 0)
	{
		bool found = false;

		for (u32 i = 0; req_len > 0 && i < fault->fc_count; i++)
			found = found || fault->fcs[i] == req[0];
		if (!found)
			return false;
	}
	if (fault->address_filter)
	{
		u32 start = 0;
		u32 qty   = 0;

		if (!request_range(req, req_len, &start, &qty))
			return false;
		if (start > fault->address_last ||
		    start + qty - 1 < fault->address_first)
			return false;
	}
	return true;
}

static inline bool
custom_has_effect(const fault_custom_t* fault, fault_effect_kind_t kind)
{
	for (u32 i = 0; i < fault->effect_count; i++)
	{
		if (fault->effects[i].kind == kind)
			return true;
	}
	return false;
}

bool
fault_set_install_custom(fault_custom_set_t* set, fault_runtime_t* runtime,
			 const fault_custom_t* fault, arena_t* arena)
{
	u32			slot  = set->count;
	fault_custom_t		entry = *fault;
	fault_stale_cache_t*	cache = NULL;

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
	cache = set->faults[slot].stale;
	if (cache == NULL &&
	    custom_has_effect(fault, FAULT_EFFECT_STALE))
	{
		if (arena == NULL)
			return false;
		cache = ARENA_PUSH_ARRAY(arena, fault_stale_cache_t, 1);
		if (cache == NULL)
			return false;
	}
	if (cache != NULL)
		memset(cache, 0, sizeof(*cache));
	entry.stale       = cache;
	entry.schedule_id = 0;
	if (entry.schedule_count > 0)
	{
		fault_t hashed = { 0 };

		hashed.schedule_count = entry.schedule_count;
		memcpy(hashed.schedule, entry.schedule, sizeof(hashed.schedule));
		entry.schedule_id = fault_schedule_hash(&hashed);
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
	for (u32 i = 0; i < set->count; i++)
	{
		fault_custom_t removed = { 0 };

		if (strncmp(set->faults[i].name, name, FAULT_CUSTOM_NAME_MAX) != 0)
			continue;
		/* The removed entry rotates behind the live ones and keeps its stale cache for the
		 * next install, since arena memory cannot be freed. */
		removed.stale = set->faults[i].stale;
		for (u32 j = i; j + 1 < set->count; j++)
		{
			set->faults[j]     = set->faults[j + 1];
			runtime->custom[j] = runtime->custom[j + 1];
		}
		set->count--;
		set->faults[set->count]     = removed;
		runtime->custom[set->count] = (fault_custom_state_t){ 0 };
		return true;
	}
	return false;
}

void
fault_custom_clear_stale(fault_custom_set_t* set)
{
	for (u32 i = 0; i < FAULT_MAX_CUSTOM; i++)
	{
		if (set->faults[i].stale != NULL)
			memset(set->faults[i].stale, 0, sizeof(*set->faults[i].stale));
	}
}

static void
stale_store(fault_stale_cache_t* cache, u8 fc, u16 start, u16 qty, const u8* resp, u32 len)
{
	fault_stale_entry_t* entry = NULL;

	if (len > FAULT_STALE_PDU_MAX)
		return;
	for (u32 i = 0; i < FAULT_STALE_ENTRIES && entry == NULL; i++)
	{
		fault_stale_entry_t* e = &cache->entries[i];

		if (e->used &&
		    e->fc == fc &&
		    e->start == start &&
		    e->qty == qty)
			entry = e;
	}
	if (entry == NULL)
	{
		entry       = &cache->entries[cache->next];
		cache->next = (u8)((cache->next + 1) % FAULT_STALE_ENTRIES);
	}
	entry->used  = true;
	entry->fc    = fc;
	entry->start = start;
	entry->qty   = qty;
	entry->len   = (u8)len;
	memcpy(entry->pdu, resp, len);
}

u32
fault_custom_apply(fault_custom_set_t* set, const fault_decision_t* decision,
		   const u8* req, u32 req_len, u8* resp, u32 len)
{
	u32	start  = 0;
	u32	qty    = 0;
	u8	fc     = req_len > 0 ? req[0] : 0;
	bool	ranged = request_range(req, req_len, &start, &qty);
	bool	is_read = fc >= 1 && fc <= 4;

	if (len < 2 ||
	    (resp[0] & 0x80) != 0 ||
	    resp[0] != fc)
		return len;
	for (u32 i = 0; i < set->count; i++)
	{
		const fault_custom_t* fault = &set->faults[i];

		if (!fault_custom_matches(fault, req, req_len))
			continue;
		if ((decision->custom_fired & (1u << i)) == 0)
		{
			if (fault->stale != NULL &&
			    is_read &&
			    ranged &&
			    custom_has_effect(fault, FAULT_EFFECT_STALE))
				stale_store(fault->stale, fc, (u16)start, (u16)qty, resp, len);
			continue;
		}
		for (u32 e = 0; e < fault->effect_count; e++)
		{
			const fault_effect_t*	effect = &fault->effects[e];
			bool			regs   = (fc == 3 || fc == 4 || fc == 23) &&
						 ranged &&
						 len == 2 + 2 * qty &&
						 resp[1] == 2 * qty;

			switch (effect->kind)
			{
			case FAULT_EFFECT_STALE:
			{
				if (fault->stale == NULL ||
				    !is_read ||
				    !ranged)
					break;
				for (u32 k = 0; k < FAULT_STALE_ENTRIES; k++)
				{
					const fault_stale_entry_t* cached = &fault->stale->entries[k];

					if (cached->used &&
					    cached->fc == fc &&
					    cached->start == start &&
					    cached->qty == qty)
					{
						memcpy(resp, cached->pdu, cached->len);
						len = cached->len;
						break;
					}
				}
			} break;
			case FAULT_EFFECT_SWAP:
			{
				u32 a = effect->a;
				u32 b = effect->b;

				if (regs &&
				    a >= start && a < start + qty &&
				    b >= start && b < start + qty)
				{
					u8* pa = resp + 2 + 2 * (a - start);
					u8* pb = resp + 2 + 2 * (b - start);
					u8  t0 = pa[0];
					u8  t1 = pa[1];

					pa[0] = pb[0];
					pa[1] = pb[1];
					pb[0] = t0;
					pb[1] = t1;
				}
			} break;
			case FAULT_EFFECT_SET:
			{
				u32 a = effect->a;

				if (regs &&
				    a >= start && a < start + qty)
				{
					u8* pa = resp + 2 + 2 * (a - start);

					pa[0] = (u8)(effect->b >> 8);
					pa[1] = (u8)effect->b;
				}
			} break;
			case FAULT_EFFECT_DROP:
			case FAULT_EFFECT_DELAY_MS:
			case FAULT_EFFECT_EXCEPTION: {} break;	/* decided in fault_decide_at() */
			case FAULT_EFFECT_COUNT:
			default: {} break;
			}
		}
	}
	return len;
}
