/**
 * @file
 * @brief The state of an endpoint or a remote and when it last changed (see elk_health_t).
 */
#ifndef HEALTH_H
#define HEALTH_H

#include "elk.h"
#include "vlib/c_types.h"

typedef struct health_track_t health_track_t;

/** @brief Remembers a state, since when it holds and how often it changed; zeroed = ELK_STATE_STARTING, not yet seen. */
struct health_track_t
{
	elk_state_t	state;
	u64		since_ms;	/**< when `state` began; 0 before the first observation */
	u64		changes;	/**< transitions seen */
};

/** @brief Records that the object is in @p state at @p now_ms; a change stamps the time and counts. */
static inline void
health_note(health_track_t* track, elk_state_t state, u64 now_ms)
{
	if (track->since_ms == 0)
		track->since_ms = now_ms;
	if (track->state == state)
		return;
	track->state    = state;
	track->since_ms = now_ms;
	track->changes++;
}

#endif
