/**
 * @file
 * @brief Fault triggers: a percent chance or a deterministic schedule, independent of the fault target.
 */
#ifndef TRIGGER_H
#define TRIGGER_H

#include "vlib/c_types.h"
#include "util/rng.h"
#include <stdbool.h>

typedef enum trigger_limits_t trigger_limits_t;
typedef struct trigger_step_t trigger_step_t;
typedef struct trigger_state_t trigger_state_t;
typedef struct trigger_schedule_t trigger_schedule_t;

/** @brief Limits of a schedule. */
enum trigger_limits_t
{
	TRIGGER_MAX_STEPS = 8,
};

/**
 * @brief One step of a deterministic request schedule.
 *
 * A step fires for exactly `count` consecutive requests after waiting `after_ms`.
 */
struct trigger_step_t
{
	u32	after_ms;
	u32	count;
};

/**
 * @brief Progress through one schedule across requests.
 *
 * `step` is the next step to start and equals the schedule's step count when it has finished.
 */
struct trigger_state_t
{
	u64	schedule_id;	/**< schedule the progress below belongs to */
	u32	source;		/**< fault source and activation time the progress belongs to */
	u64	origin_ms;
	u16	step;
	u32	remaining;	/**< requests left in the active step */
	u64	next_at_ms;	/**< earliest start time for `step` */
};

/** @brief What the schedule machinery needs of a trigger: its id, overlay origin and steps. */
struct trigger_schedule_t
{
	u64			id;		/**< 0 = no schedule */
	u32			source;		/**< 0 = base, else overlay; with origin_ms, the schedule origin */
	u64			origin_ms;
	u32			count;
	const trigger_step_t*	steps;
};

/**
 * @brief The stable, nonzero id of a schedule (FNV-1a over count and steps).
 *
 * A runtime notices a changed definition by its id.
 */
u64	trigger_schedule_hash(u32 count, const trigger_step_t* steps);

/**
 * @brief Advances `state` over `def` and tells whether this request fires.
 *
 * `start_ms` is the schedule origin when `def->source` is 0. Progress belonging to another
 * schedule is reset first. A schedule with id 0 never fires.
 */
bool	trigger_schedule_fires(const trigger_schedule_t* def, trigger_state_t* state, u64 now_ms,
			       u64 start_ms);

/**
 * @brief Decides one request: a percent roll when `def->id` is 0, else the schedule.
 *
 * With no schedule any earlier schedule progress in `state` is dropped.
 */
bool	trigger_fires(rng_t* rng, u32 percent, const trigger_schedule_t* def, trigger_state_t* state,
		      u64 now_ms, u64 start_ms);

#endif
