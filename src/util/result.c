/**
 * @file
 * @brief The names of the result codes: elk_result_t (include/elk.h) is the one result enum
 *        of every layer, this is its one name table.
 */
#include "elk.h"
#include "vlib/c_types.h"
#include "vlib/macros.h"

/** @brief Indexed by elk_result_t; a code added to the enum gets its name here. */
static const char* const RESULT_NAMES[] = {
	[ELK_OK]              = "ELK_OK",
	[ELK_ERR_INVALID]     = "ELK_ERR_INVALID",
	[ELK_ERR_SERIAL]      = "ELK_ERR_SERIAL",
	[ELK_ERR_LISTEN]      = "ELK_ERR_LISTEN",
	[ELK_ERR_CONFIG]      = "ELK_ERR_CONFIG",
	[ELK_ERR_UNSUPPORTED] = "ELK_ERR_UNSUPPORTED",
	[ELK_ERR_NOMEM]       = "ELK_ERR_NOMEM",
	[ELK_ERR_IO]          = "ELK_ERR_IO",
	[ELK_ERR_TIMEOUT]     = "ELK_ERR_TIMEOUT",
	[ELK_ERR_EXCEPTION]   = "ELK_ERR_EXCEPTION",
	[ELK_ERR_FRAME]       = "ELK_ERR_FRAME",
	[ELK_PENDING]         = "ELK_PENDING",
	[ELK_ERR_NO_VALUE]    = "ELK_ERR_NO_VALUE",
	[ELK_STOPPED]         = "ELK_STOPPED",
};

const char*
elk_result_name(elk_result_t result)
{
	return (u32)result < ARRAY_COUNT(RESULT_NAMES) ? RESULT_NAMES[result] : "ELK_RESULT_UNKNOWN";
}
