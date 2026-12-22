/**
 * @file
 * @brief A write of a point that came in over MQTT, shared by the broker and the publisher; see mqtt_write.h.
 */
#include "mqtt/mqtt_write.h"
#include "device/action.h"
#include "device/encode.h"
#include "device/machine.h"
#include "mqtt/mqtt_payload.h"
#include "util/log.h"
#include "util/mqtt_wire.h"
#include "vlib/macros.h"
#include <string.h>

static const char* const WRITE_RESULT_NAMES[MQTT_WRITE_COUNT] = {
	[MQTT_WRITE_OK]			= "ok",
	[MQTT_WRITE_NOT_WRITABLE]	= "not_writable",
	[MQTT_WRITE_MACHINE]		= "machine",
	[MQTT_WRITE_OUT_OF_RANGE]	= "out_of_range",
	[MQTT_WRITE_BAD_PAYLOAD]	= "bad_payload",
	[MQTT_WRITE_UNKNOWN_TOPIC]	= "unknown_topic",
	[MQTT_WRITE_VETOED]		= "vetoed",
};

const char*
mqtt_write_result_name(mqtt_write_result_t result)
{
	return (unsigned)result < MQTT_WRITE_COUNT ? WRITE_RESULT_NAMES[result] : "unknown";
}

/* The words a Modbus write of this value would store, for the hooks. Returns how many. */
static u32
hook_words(const point_t* point, const val_t* in, const char* text, u32 text_len, u16 words[DEVICE_MAX_STRING_REGISTERS])
{
	if (point->type == VT_STRING)
	{
		u8	bytes[2 * DEVICE_MAX_STRING_REGISTERS];

		memset(bytes, point->padding, 2u * point->length);
		memcpy(bytes, text, text_len);
		encode_string(point->byte_order, bytes, point->length, words);
		return point->length;
	}
	if (point->type == VT_BOOL)
	{
		words[0] = in->b ? 1 : 0;
		return 1;
	}
	return encode_value(point->type, point->order, point->byte_order, in->n, words);
}

/* The decoded value of a number or bool payload, or NULL with the reason in @p reason. */
static bool
payload_value(const point_t* point, const u8* payload, u32 n, val_t* out)
{
	elk_value_t	v = { 0 };

	if (mqtt_payload_parse((elk_value_type_t)point->type, payload, n, &v) != NULL)
		return false;
	if (point->type == VT_BOOL)
	{
		*out = (val_t){ .type = VAL_BOOL, .b = v.value.as_bool };
		return true;
	}
	*out = (val_t){ .type = VAL_NUM };
	switch (point->type)
	{
		case VT_U16:	out->n = (f64)v.value.as_u16; break;
		case VT_S16:	out->n = (f64)v.value.as_s16; break;
		case VT_U32:	out->n = (f64)v.value.as_u32; break;
		case VT_S32:	out->n = (f64)v.value.as_s32; break;
		case VT_U64:	out->n = (f64)v.value.as_u64; break;
		case VT_S64:	out->n = (f64)v.value.as_s64; break;
		case VT_F32:	out->n = (f64)v.value.as_f32; break;
		case VT_F64:	out->n = v.value.as_f64; break;
		case VT_BOOL:
		case VT_STRING:
		default:	return false;
	}
	return true;
}

mqtt_write_result_t
mqtt_write_point(device_t* const* devices, u32 count, rng_t* rng, const char* topic, u32 topic_len,
		 const u8* payload, u32 payload_len, u64 now_ms, device_t** dev_out, fault_decision_t* decision)
{
	char		path[MQTT_TOPIC_MAX + 1];
	char		text[2 * DEVICE_MAX_STRING_REGISTERS + 1];
	u16		words[DEVICE_MAX_STRING_REGISTERS];
	device_t*	dev;
	const point_t*	point;
	u32		index = 0;
	val_t		value = { 0 };
	bool		is_text;
	client_write_t	check;

	if (topic_len > MQTT_TOPIC_MAX)
		return MQTT_WRITE_UNKNOWN_TOPIC;
	memcpy(path, topic, topic_len);
	path[topic_len] = '\0';
	dev = (device_t*)device_mqtt_find(devices, count, path, NULL, &index);
	if (!dev)
		return MQTT_WRITE_UNKNOWN_TOPIC;
	/* The faults of a device are decided once per request, whatever came of it. */
	{
		fault_set_t	faults = device_effective_faults(dev);

		*decision = fault_decide_at(&faults, rng, &dev->fault_runtime, now_ms, dev->start_ms);
	}
	*dev_out = dev;
	point   = &dev->points[index];
	is_text = point->type == VT_STRING;
	if (!is_text &&
	    !payload_value(point, payload, payload_len, &value))
		return MQTT_WRITE_BAD_PAYLOAD;
	check = device_client_write_check(dev, index, is_text ? NULL : &value, payload_len);
	switch (check)
	{
		case CLIENT_WRITE_OK: { } break;
		case CLIENT_WRITE_NOT_WRITABLE: { return MQTT_WRITE_NOT_WRITABLE; } break;
		case CLIENT_WRITE_MACHINE: { return MQTT_WRITE_MACHINE; } break;
		case CLIENT_WRITE_OUT_OF_RANGE: { return MQTT_WRITE_OUT_OF_RANGE; } break;
		case CLIENT_WRITE_INVALID: { return MQTT_WRITE_BAD_PAYLOAD; } break;
		default: { INVALID_CODE_PATH; } break;
	}
	if (is_text)
		memcpy(text, payload, payload_len);
	{
		device_access_t	access = { .protocol = ACCESS_MQTT, .write = true, .space = point->space,
					   .address = point->space == SPACE_NONE ? 0 : point->address,
					   .count = point_width(point), .values = words, .target = ACCESS_TABLE };

		hook_words(point, &value, text, payload_len, words);
		if (dev->access_fn &&
		    dev->access_fn(dev->access_user, dev, &access) != 0)
			return MQTT_WRITE_VETOED;
		if (!(is_text ? device_client_write_text(dev, index, text, payload_len)
			      : device_client_write_point(dev, index, &value)))
			return MQTT_WRITE_NOT_WRITABLE;
		if (dev->written_fn)
			dev->written_fn(dev->written_user, dev, &access);
		if (point->space != SPACE_NONE &&
		    !device_actions_on_write(dev, &access))
			LOG_DEBUG("mqtt write of '%s': an on-write action failed (the write stays)", path);
	}
	return MQTT_WRITE_OK;
}
