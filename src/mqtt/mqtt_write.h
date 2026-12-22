/**
 * @file
 * @brief Writes the point a topic names, as a Modbus client write of the same value would.
 */
#ifndef MQTT_WRITE_H
#define MQTT_WRITE_H

#include "device/device.h"
#include "device/fault.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef enum mqtt_write_result_t mqtt_write_result_t;

/** @brief What became of a PUBLISH of a client, the label of the writes counter. */
enum mqtt_write_result_t
{
	MQTT_WRITE_OK,		/**< the point was written */
	MQTT_WRITE_NOT_WRITABLE,	/**< the point refuses client writes (access read-only or private) or is in a read-only table */
	MQTT_WRITE_MACHINE,	/**< a machine drives the point */
	MQTT_WRITE_OUT_OF_RANGE,/**< the value is outside the point's range */
	MQTT_WRITE_BAD_PAYLOAD,	/**< the payload is no value of the point's type */
	MQTT_WRITE_UNKNOWN_TOPIC,	/**< the topic is no point (relayed to the subscribers) */
	MQTT_WRITE_VETOED,	/**< the host's access hook refused the write */
	MQTT_WRITE_FUNCTION,	/**< the topic is a function of a device, which was called */
	MQTT_WRITE_COUNT,
};

/** @brief The name of a write result, as `result` label and in logs. */
const char*	mqtt_write_result_name(mqtt_write_result_t result);

/**
 * @brief Writes the point at @p topic (`prefix/topic`, not NUL-terminated) with the text of @p payload.
 *
 * The access hook may veto, a refused value is not written, and the written hook and the on-write
 * actions of a mapped point run. @p dev receives the device written (untouched for a topic that is
 * no point) and @p decision its fault decision, drawn from @p rng.
 */
mqtt_write_result_t	mqtt_write_point(device_t* const* devices, u32 count, rng_t* rng, const char* topic,
					 u32 topic_len, const u8* payload, u32 payload_len, u64 now_ms,
					 device_t** dev, fault_decision_t* decision);

/** @brief Whether @p topic (not NUL-terminated) is the topic of a point. */
bool	mqtt_topic_is_point(device_t* const* devices, u32 count, const char* topic, u32 topic_len);

/**
 * @brief Calls the function at @p topic with @p payload: the matching case's statements run, and its
 *        reply (or the callback's) is written to @p reply.
 *
 * `dev` receives the function's device, `decision` its fault decision, drawn from `rng`, and `reply_len`
 * the length of the reply, -1 when there is nothing to answer (no matching case, `no-response`, a failed
 * statement, or a fault). Returns false when the topic is no function.
 */
bool	mqtt_call_function(device_t* const* devices, u32 count, rng_t* rng, const char* topic, u32 topic_len,
			   const u8* payload, u32 payload_len, u64 now_ms, device_t** dev, fault_decision_t* decision,
			   u8* reply, u32 cap, int* reply_len);

#endif
