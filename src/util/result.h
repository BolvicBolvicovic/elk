/**
 * @file
 * @brief The name of a result code, for logs and tests (the public list is ELK_RESULTS in include/elk.h).
 */
#ifndef RESULT_H
#define RESULT_H

#include "elk.h"

/** @brief The constant's name, e.g. "ELK_ERR_TIMEOUT", or "ELK_RESULT_UNKNOWN" for a value out of range. */
const char*	result_name(elk_result_t result);

#endif
