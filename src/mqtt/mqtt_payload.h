/**
 * @file
 * @brief The text of a point's value as an MQTT payload, shared by the publisher and the broker.
 */
#ifndef MQTT_PAYLOAD_H
#define MQTT_PAYLOAD_H

#include "device/watch.h"
#include "vlib/c_types.h"

/**
 * @brief Writes the payload text of the value in @p event (a bool as `true`/`false`, an integer in decimal,
 *        a float in the shortest text that reads back the same, a string as it is) and returns its length.
 *
 * @p out holds @p cap bytes (a NUL is written); a text longer than @p cap - 1 bytes is cut.
 */
u32	mqtt_event_payload(const watch_event_t* event, char* out, u32 cap);

#endif
