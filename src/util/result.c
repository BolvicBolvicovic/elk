/**
 * @file
 * @brief The names of the result codes: mogbus_result_t (include/mogbus.h) is the one result enum
 *        of every layer, this is its one name table.
 */
#include "mogbus.h"
#include "vlib/c_types.h"
#include "vlib/macros.h"

/** @brief Indexed by mogbus_result_t; a code added to the enum gets its name here. */
static const char* const RESULT_NAMES[] = {
	[MOGBUS_OK]              = "MOGBUS_OK",
	[MOGBUS_ERR_INVALID]     = "MOGBUS_ERR_INVALID",
	[MOGBUS_ERR_SERIAL]      = "MOGBUS_ERR_SERIAL",
	[MOGBUS_ERR_LISTEN]      = "MOGBUS_ERR_LISTEN",
	[MOGBUS_ERR_CONFIG]      = "MOGBUS_ERR_CONFIG",
	[MOGBUS_ERR_UNSUPPORTED] = "MOGBUS_ERR_UNSUPPORTED",
	[MOGBUS_ERR_NOMEM]       = "MOGBUS_ERR_NOMEM",
	[MOGBUS_ERR_IO]          = "MOGBUS_ERR_IO",
	[MOGBUS_ERR_TIMEOUT]     = "MOGBUS_ERR_TIMEOUT",
	[MOGBUS_ERR_EXCEPTION]   = "MOGBUS_ERR_EXCEPTION",
	[MOGBUS_ERR_FRAME]       = "MOGBUS_ERR_FRAME",
	[MOGBUS_PENDING]         = "MOGBUS_PENDING",
};

const char*
mogbus_result_name(mogbus_result_t result)
{
	return (u32)result < ARRAY_COUNT(RESULT_NAMES) ? RESULT_NAMES[result] : "MOGBUS_RESULT_UNKNOWN";
}
