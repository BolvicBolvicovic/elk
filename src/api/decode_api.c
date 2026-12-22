/**
 * @file
 * @brief elk_modbus_decode_frame() and elk_mqtt_decode_packet(): the public wrappers of the frame decoder (`src/decode/`).
 *
 * It touches no context, so it takes no lock and may run on any thread.
 */
#include "elk.h"
#include "decode/decode.h"

elk_result_t
elk_modbus_decode_frame(const uint8_t* data, size_t size, elk_modbus_framing_t framing,
		    elk_modbus_direction_t direction, bool json, char* out, size_t cap, size_t* len)
{
	u32		written = 0;
	elk_result_t	result;

	if (len)
		*len = 0;
	if (size > DECODE_MAX_FRAME ||
	    cap > 0xFFFFFFFFu ||
	    (unsigned)framing > ELK_MODBUS_FRAMING_ASCII ||
	    (unsigned)direction > ELK_MODBUS_DIRECTION_RESPONSE)
		return ELK_ERR_INVALID;
	result = decode_frame(data, (u32)size, (decode_framing_t)framing, (decode_direction_t)direction,
			      json, out, (u32)cap, &written);
	if (len)
		*len = written;
	return result;
}

elk_result_t
elk_mqtt_decode_packet(const uint8_t* data, size_t size, bool json, char* out, size_t cap, size_t* len)
{
	u32		written = 0;
	elk_result_t	result;

	if (len)
		*len = 0;
	if (size > DECODE_MAX_FRAME ||
	    cap > 0xFFFFFFFFu)
		return ELK_ERR_INVALID;
	result = decode_mqtt_packet(data, (u32)size, json, out, (u32)cap, &written);
	if (len)
		*len = written;
	return result;
}
