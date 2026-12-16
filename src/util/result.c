/**
 * @file
 * @brief The names of the result codes: elk_result_t (include/elk.h) is the one result enum
 *        of every layer, this is its one name table.
 */
#include "util/result.h"
#include "vlib/c_types.h"
#include "vlib/macros.h"

/** @brief Indexed by elk_result_t; ELK_RESULTS lists them. */
static const char* const RESULT_NAMES[] = {
#define RESULT_NAME(code) [code] = #code,
	ELK_RESULTS(RESULT_NAME)
#undef RESULT_NAME
};

const char*
result_name(elk_result_t result)
{
	return (u32)result < ARRAY_COUNT(RESULT_NAMES) ? RESULT_NAMES[result] : "ELK_RESULT_UNKNOWN";
}
