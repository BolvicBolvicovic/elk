/**
 * @file
 * @brief The one conversion of a point description, shared by the C API and the config loader.
 */
#ifndef POINT_OPTIONS_H
#define POINT_OPTIONS_H

#include "elk.h"
#include "device/device.h"

/** @brief The config and control API names of the elk_point_access_t values, indexed by the value. */
extern const char* const POINT_ACCESS_NAMES[ELK_POINT_ACCESS_COUNT];

/** @brief The elk_point_access_t that a point's `read_only` and `readable` stand for. */
elk_point_access_t	point_access(const point_t* point);

/** @brief The point a lag follows, as the table and first address the device stores. */
typedef struct lag_follow_t lag_follow_t;

/** @brief See lag_follow_t. */
struct lag_follow_t
{
	space_kind_t	space;		/**< table of the followed point */
	u32		address;	/**< first address of the followed point */
};

/**
 * @brief Fills @p out from @p in; strings are borrowed until device_add_point() copies them.
 *        The on_read and on_write callbacks are not part of it.
 *
 * @p follow is the point a lag follows (the caller resolved it: the API from a name, the config
 * from a table and address), or NULL for the constant `in->lag.target`.
 * Returns NULL, or why the description is not a point; @p out is then untouched.
 */
const char*	point_from_public(const elk_point_t* in, const lag_follow_t* follow, point_t* out);

#endif
