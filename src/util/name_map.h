/**
 * @file
 * @brief A map from a name to an index, backed by vlib/swissmap.h: how a context finds a device and
 *        a device finds a point by name.
 *
 * A map is sized from its limit when it is created and takes its memory from an arena then, so adding
 * or looking up an entry never allocates. The map keeps the key pointer it is given, not a copy: the
 * name must stay alive as long as the entry (a device name lives in its device, a point name in the
 * arena of its device).
 */
#ifndef UTIL_NAME_MAP_H
#define UTIL_NAME_MAP_H

#include "vlib/swissmap.h"

SWISSMAP_DECLARE_DEFAULT(name_map, u32)

/** @brief Forgets every entry and keeps the memory, so the map can be filled again. */
static inline void
name_map_clear(name_map* map)
{
	swiss_init_ctrl(map->ctrl, map->capacity);
	map->size = 0;
}

#endif
