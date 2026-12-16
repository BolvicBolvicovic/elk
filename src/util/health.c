/**
 * @file
 * @brief The names of the states of an endpoint or a remote.
 */
#include "util/health.h"
#include "vlib/macros.h"

/** @brief Indexed by elk_state_t; ELK_STATES lists them. */
static const char* const STATE_NAMES[] = {
#define STATE_NAME(constant, text) [constant] = text,
	ELK_STATES(STATE_NAME)
#undef STATE_NAME
};

const char*
health_state_name(elk_state_t state)
{
	return (unsigned)state < ARRAY_COUNT(STATE_NAMES) ? STATE_NAMES[state] : "unknown";
}
