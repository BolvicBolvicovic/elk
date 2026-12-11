/**
 * @file
 * @brief The one conversion of a point description, shared by the C API and the config loader.
 */
#ifndef POINT_OPTIONS_H
#define POINT_OPTIONS_H

#include "elk.h"
#include "device/device.h"

/**
 * @brief Fills @p out from @p in; strings are borrowed until device_add_point() copies them.
 *        The on_read and on_write callbacks are not part of it.
 *
 * Returns NULL, or why the description is not a point; @p out is then untouched.
 */
const char*	point_from_public(const elk_point_t* in, point_t* out);

#endif
