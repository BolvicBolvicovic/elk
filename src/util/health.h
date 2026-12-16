/**
 * @file
 * @brief The state of an endpoint or a remote and when it last changed (see elk_health_t).
 */
#ifndef HEALTH_H
#define HEALTH_H

#include "elk.h"
#include "vlib/c_types.h"

typedef struct health_sink_t health_sink_t;
typedef struct health_track_t health_track_t;

/** @brief Where a change of state is reported: the hook of the host (elk_set_state_hook()); `fn` NULL = nobody listens. */
struct health_sink_t
{
	elk_state_fn	fn;
	void*		user;
};

/** @brief Remembers a state, since when it holds and how often it changed; zeroed = ELK_STATE_STARTING, not yet seen. */
struct health_track_t
{
	elk_state_t	state;
	u64		since_ms;	/**< when `state` began; 0 before the first observation */
	u64		changes;	/**< transitions seen */
	elk_object_kind_t kind;		/**< what the tracked object is, for the report */
	const char*	name;		/**< its name, owned by the object; NULL = report nothing */
	const health_sink_t* sink;	/**< where a change goes; NULL = nowhere */
};

/**
 * @brief Records that the object is in @p state at @p now_ms; a change stamps the time and counts,
 *        then goes to the sink with @p detail (why, "" when up), after the track is updated.
 */
static inline void
health_note(health_track_t* track, elk_state_t state, const char* detail, u64 now_ms)
{
	elk_state_t from = track->state;

	if (track->since_ms == 0)
		track->since_ms = now_ms;
	if (from == state)
		return;
	track->state    = state;
	track->since_ms = now_ms;
	track->changes++;
	if (track->sink &&
	    track->sink->fn &&
	    track->name)
	{
		elk_state_change_t change = { .kind = track->kind, .name = track->name, .from = from, .to = state,
					      .changes = track->changes, .detail = detail ? detail : "" };

		track->sink->fn(track->sink->user, &change);
	}
}

/** @brief The name of a state: "starting", "up", "down" or "stopped"; "unknown" for a value out of range. */
const char*	health_state_name(elk_state_t state);

#endif
