/**
 * @file
 * @brief What the in-tree tests need from the API layer beyond include/elk.h.
 */
#ifndef ELK_INTERNAL_H
#define ELK_INTERNAL_H

#include "device/device.h"
#include "elk.h"

/** @brief The device an id names, or NULL. For tests that drive the device layer directly. */
device_t*	elk_device_internal(elk_t* ctx, elk_device_id_t dev);

#endif
