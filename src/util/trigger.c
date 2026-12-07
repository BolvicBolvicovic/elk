/**
 * @file
 * @brief Fault triggers: schedule hashing and progress, percent rolls.
 */
#include "util/trigger.h"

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
trigger_schedule_hash(u32 count, const trigger_step_t* steps)
{
	u64	hash = 14695981039346656037ULL; /* FNV-1a 64-bit offset basis */

	hash = hash_u32(hash, count);
	for (u32 i = 0; i < count; i++)
	{
		hash = hash_u32(hash, steps[i].after_ms);
		hash = hash_u32(hash, steps[i].count);
	}
	return hash ? hash : 1;
}

static inline void
schedule_advance(trigger_state_t* state, const trigger_schedule_t* def, u64 from_ms)
{
	state->step++;
	state->remaining = 0;
	if (state->step < def->count)
		state->next_at_ms = from_ms + def->steps[state->step].after_ms;
}

bool
trigger_schedule_fires(const trigger_schedule_t* def, trigger_state_t* state, u64 now_ms, u64 start_ms)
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

bool
trigger_fires(rng_t* rng, u32 percent, const trigger_schedule_t* def, trigger_state_t* state,
	      u64 now_ms, u64 start_ms)
{
	if (def->id == 0)
	{
		if (state->schedule_id != 0)
			*state = (trigger_state_t){ 0 };
		return rng_percent(rng, percent);
	}
	return trigger_schedule_fires(def, state, now_ms, start_ms);
}
