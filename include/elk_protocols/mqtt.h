/**
 * @file
 * @brief Public C API of elk for MQTT: the calls that only make sense for MQTT (the packet decoder).
 *
 * Every name starts with elk_mqtt_. It is included by elk.h, so a program includes elk.h only.
 */
#ifndef ELK_CALLS_DECLARED
#include "../elk.h"
#endif

#if defined(ELK_CALLS_DECLARED) && !defined(ELK_PROTOCOLS_MQTT_H)
#define ELK_PROTOCOLS_MQTT_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @name Decoding packets
 * @{
 */

/**
 * @brief Decodes one captured MQTT 3.1.1 packet into readable text or one JSON object.
 *
 * It needs no context and no broker, does not allocate and may be called from any thread. A
 * damaged packet is still decoded as far as possible and its problems are listed. The password of
 * a CONNECT is never written, only whether there is one.
 *
 * @param data The packet: fixed header and body.
 * @param size Its length, at most 4096 bytes.
 * @param json One compact JSON object instead of `key: value` lines.
 * @param out Receives the NUL-terminated text.
 * @param out_capacity Size of @p out; ELK_MAX_DECODE_BUFFER always suffices.
 * @param out_length Receives the text length without the NUL; may be NULL.
 * @return ELK_OK; ELK_ERR_FRAME when the packet is malformed (the text is complete); ELK_ERR_NOMEM
 *         when @p out is too small (the text is cut); ELK_ERR_INVALID for NULL arguments or a
 *         packet above 4096 bytes.
 */
ELK_API elk_result_t	elk_mqtt_decode_packet(const uint8_t* data, size_t size, bool json, char* out,
					       size_t out_capacity, size_t* out_length);
/** @} */

#ifdef __cplusplus
}
#endif

#endif
