/**
 * @file
 * @brief elk_client_read() and elk_client_write() on a client of ELK_TRANSPORT_MQTT.
 */
#ifndef API_CLIENT_MQTT_API_H
#define API_CLIENT_MQTT_API_H

#include "elk.h"

/**
 * @brief Reads the retained message of the topic `target->id.mqtt` as the type of the target.
 * @return ELK_OK, ELK_ERR_NO_VALUE when none is held, or an error as for elk_client_read().
 */
elk_result_t	client_value_mqtt_read(elk_client_t* client, const elk_target_t* target, elk_value_t* out);

/** @brief Publishes a value of the type of the target to the topic `target->id.mqtt` (QoS 0, the retain flag of the options). */
elk_result_t	client_value_mqtt_write(elk_client_t* client, const elk_target_t* target, const elk_value_t* value);

#endif
