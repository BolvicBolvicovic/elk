/**
 * @file
 * @brief Frame decoder: a captured MBAP, RTU or ASCII frame, or an MQTT packet, as readable text or one JSON object.
 */
#ifndef DECODE_H
#define DECODE_H

#include "elk.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum decode_framing_t decode_framing_t;
typedef enum decode_direction_t decode_direction_t;

/** @brief The largest frame decode_frame() accepts, in bytes. */
#define DECODE_MAX_FRAME	4096

/** @brief Which ADU format the bytes are in. */
enum decode_framing_t
{
	DECODE_FRAMING_AUTO,	/**< detect it from the bytes */
	DECODE_FRAMING_MBAP,
	DECODE_FRAMING_RTU,
	DECODE_FRAMING_ASCII,
};

/** @brief Whether the PDU is a request or a response. */
enum decode_direction_t
{
	DECODE_DIRECTION_AUTO,	/**< infer it from the length and the byte count */
	DECODE_DIRECTION_REQUEST,
	DECODE_DIRECTION_RESPONSE,
};

/**
 * @brief Decodes one frame into `out` as text or as one compact JSON object (no trailing
 *        newline).
 *
 * Nothing is allocated and the output is always NUL-terminated within `cap`. `*len` receives the
 * text length, without the NUL. A frame that is damaged (bad checksum, truncated, wrong length)
 * still prints every field that could be read, then lists the problems.
 *
 * Returns ELK_OK, ELK_ERR_FRAME when the frame is malformed (decoded as far as possible, the
 * text lists what is wrong), ELK_ERR_NOMEM when `out` was too small (the text is cut), or
 * ELK_ERR_INVALID for NULL arguments, no output room or a frame above DECODE_MAX_FRAME.
 */
elk_result_t	decode_frame(const u8* data, u32 size, decode_framing_t framing,
			     decode_direction_t direction, bool json, char* out, u32 cap, u32* len);

/**
 * @brief Decodes one MQTT 3.1.1 packet into `out`, with the output and return values of
 *        decode_frame(). Bytes after the packet are a problem; a password is never printed.
 */
elk_result_t	decode_mqtt_packet(const u8* data, u32 size, bool json, char* out, u32 cap, u32* len);

#endif
