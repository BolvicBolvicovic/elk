/**
 * @file
 * @brief Lookup and checks of the elk_id_t arrays that devices, points and targets carry.
 */
#ifndef IDS_H
#define IDS_H

#include "elk.h"

/** @brief The id of @p protocol among the @p count entries of @p ids, or NULL when there is none. */
const elk_id_t*	ids_find(const elk_id_t* ids, size_t count, elk_protocol_t protocol);

/**
 * @brief Checks a list of ids: every protocol is known and none is given twice.
 *
 * Returns NULL, or why the list is invalid. A NULL @p ids is valid only with a count of 0.
 */
const char*	ids_check(const elk_id_t* ids, size_t count);

#endif
