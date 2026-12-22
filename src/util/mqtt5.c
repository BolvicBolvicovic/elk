/**
 * @file
 * @brief MQTT 5 properties and the broker's form of a message; see mqtt5.h.
 */
#include "util/mqtt5.h"
#include "vlib/macros.h"
#include <string.h>

/** @brief How a property's value is laid out. */
enum
{
	KIND_NONE,
	KIND_BYTE,
	KIND_TWO,
	KIND_FOUR,
	KIND_VARINT,
	KIND_STRING,
	KIND_BINARY,
	KIND_PAIR,
};

static const u8 KINDS[] = {
	[MQTT5_PAYLOAD_FORMAT]		= KIND_BYTE,
	[MQTT5_MESSAGE_EXPIRY]		= KIND_FOUR,
	[MQTT5_CONTENT_TYPE]		= KIND_STRING,
	[MQTT5_RESPONSE_TOPIC]		= KIND_STRING,
	[MQTT5_CORRELATION_DATA]	= KIND_BINARY,
	[MQTT5_SUBSCRIPTION_ID]		= KIND_VARINT,
	[MQTT5_SESSION_EXPIRY]		= KIND_FOUR,
	[MQTT5_ASSIGNED_CLIENT_ID]	= KIND_STRING,
	[MQTT5_AUTH_METHOD]		= KIND_STRING,
	[MQTT5_AUTH_DATA]		= KIND_BINARY,
	[MQTT5_REQUEST_PROBLEM_INFO]	= KIND_BYTE,
	[MQTT5_WILL_DELAY]		= KIND_FOUR,
	[MQTT5_REQUEST_RESPONSE_INFO]	= KIND_BYTE,
	[MQTT5_REASON_STRING]		= KIND_STRING,
	[MQTT5_RECEIVE_MAXIMUM]		= KIND_TWO,
	[MQTT5_TOPIC_ALIAS_MAXIMUM]	= KIND_TWO,
	[MQTT5_TOPIC_ALIAS]		= KIND_TWO,
	[MQTT5_USER_PROPERTY]		= KIND_PAIR,
	[MQTT5_MAXIMUM_PACKET_SIZE]	= KIND_FOUR,
	[MQTT5_SUBSCRIPTION_IDS_AVAILABLE] = KIND_BYTE,
	[MQTT5_SHARED_AVAILABLE]	= KIND_BYTE,
};

#define BIT_OF(id)	(1ull << (id))

/** @brief The properties a client may send in each packet. */
static const u64 ALLOWED[] = {
	[MQTT5_IN_CONNECT]	= BIT_OF(MQTT5_SESSION_EXPIRY) | BIT_OF(MQTT5_RECEIVE_MAXIMUM) |
				  BIT_OF(MQTT5_MAXIMUM_PACKET_SIZE) | BIT_OF(MQTT5_TOPIC_ALIAS_MAXIMUM) |
				  BIT_OF(MQTT5_REQUEST_RESPONSE_INFO) | BIT_OF(MQTT5_REQUEST_PROBLEM_INFO) |
				  BIT_OF(MQTT5_AUTH_METHOD) | BIT_OF(MQTT5_AUTH_DATA) | BIT_OF(MQTT5_USER_PROPERTY),
	[MQTT5_IN_WILL]		= BIT_OF(MQTT5_WILL_DELAY) | BIT_OF(MQTT5_PAYLOAD_FORMAT) | BIT_OF(MQTT5_MESSAGE_EXPIRY) |
				  BIT_OF(MQTT5_CONTENT_TYPE) | BIT_OF(MQTT5_RESPONSE_TOPIC) |
				  BIT_OF(MQTT5_CORRELATION_DATA) | BIT_OF(MQTT5_USER_PROPERTY),
	[MQTT5_IN_PUBLISH]	= BIT_OF(MQTT5_PAYLOAD_FORMAT) | BIT_OF(MQTT5_MESSAGE_EXPIRY) | BIT_OF(MQTT5_CONTENT_TYPE) |
				  BIT_OF(MQTT5_RESPONSE_TOPIC) | BIT_OF(MQTT5_CORRELATION_DATA) |
				  BIT_OF(MQTT5_USER_PROPERTY),
	[MQTT5_IN_SUBSCRIBE]	= BIT_OF(MQTT5_USER_PROPERTY),	/* no subscription identifiers: CONNACK said so */
	[MQTT5_IN_UNSUBSCRIBE]	= BIT_OF(MQTT5_USER_PROPERTY),
	[MQTT5_IN_DISCONNECT]	= BIT_OF(MQTT5_SESSION_EXPIRY) | BIT_OF(MQTT5_REASON_STRING) | BIT_OF(MQTT5_USER_PROPERTY),
	[MQTT5_IN_ACK]		= BIT_OF(MQTT5_REASON_STRING) | BIT_OF(MQTT5_USER_PROPERTY),
};

static void
put32(u8* p, u32 v)
{
	p[0] = (u8)(v >> 24);
	p[1] = (u8)(v >> 16);
	p[2] = (u8)(v >> 8);
	p[3] = (u8)v;
}

/* A variable byte integer of at most 4 bytes. */
static bool
read_varint(const u8* buf, u32 len, u32* pos, u32* out)
{
	u32	value = 0;

	for (u32 i = 0; i < 4 && *pos < len; i++)
	{
		u8	byte = buf[(*pos)++];

		value |= (u32)(byte & 0x7F) << (7 * i);
		if (!(byte & 0x80))
		{
			*out = value;
			return true;
		}
	}
	return false;
}

static bool
read_bytes(const u8* buf, u32 len, u32* pos, const u8** out, u32* out_len)
{
	u32	n;

	if (len - *pos < 2)
		return false;
	n = (u32)buf[*pos] << 8 | buf[*pos + 1];
	if (n > len - *pos - 2)
		return false;
	*out     = buf + *pos + 2;
	*out_len = n;
	*pos    += 2 + n;
	return true;
}

bool
mqtt5_property_next(const u8* props, u32 len, u32* offset, mqtt5_property_t* out)
{
	u32	pos = *offset;
	u32	fixed = 0;
	u8	kind;

	memset(out, 0, sizeof(*out));
	if (pos >= len)
		return false;
	out->start = pos;
	out->id    = props[pos++];
	kind       = out->id < ARRAY_COUNT(KINDS) ? KINDS[out->id] : KIND_NONE;
	switch (kind)
	{
		case KIND_BYTE:		{ fixed = 1; } break;
		case KIND_TWO:		{ fixed = 2; } break;
		case KIND_FOUR:		{ fixed = 4; } break;
		case KIND_VARINT:
		{
			if (!read_varint(props, len, &pos, &out->number))
				return false;
		} break;
		case KIND_STRING:
		case KIND_BINARY:
		{
			if (!read_bytes(props, len, &pos, &out->data, &out->len))
				return false;
		} break;
		case KIND_PAIR:
		{
			if (!read_bytes(props, len, &pos, &out->data, &out->len) ||
			    !read_bytes(props, len, &pos, &out->value, &out->value_len))
				return false;
		} break;
		default:		{ return false; } break;
	}
	if (len - pos < fixed)
		return false;
	for (u32 i = 0; i < fixed; i++)
		out->number = out->number << 8 | props[pos++];
	out->size = pos - out->start;
	*offset   = pos;
	return true;
}

bool
mqtt5_property_find(const u8* props, u32 len, u8 id, mqtt5_property_t* out)
{
	u32	offset = 0;

	while (mqtt5_property_next(props, len, &offset, out))
	{
		if (out->id == id)
			return true;
	}
	return false;
}

u32
mqtt5_property_number(const u8* props, u32 len, u8 id, u32 fallback)
{
	mqtt5_property_t	p;

	return mqtt5_property_find(props, len, id, &p) ? p.number : fallback;
}

bool
mqtt5_properties_ok(const u8* props, u32 len, int in)
{
	mqtt5_property_t	p;
	u32			offset = 0;
	u64			seen = 0;

	while (mqtt5_property_next(props, len, &offset, &p))
	{
		u64	bit = BIT_OF(p.id);

		if (!(ALLOWED[in] & bit) ||
		    (p.id != MQTT5_USER_PROPERTY && (seen & bit)))
			return false;
		seen |= bit;
		if (KINDS[p.id] == KIND_BYTE &&
		    p.number > 1)
			return false;
		if ((p.id == MQTT5_RECEIVE_MAXIMUM || p.id == MQTT5_MAXIMUM_PACKET_SIZE) &&
		    p.number == 0)
			return false;
		if (p.id == MQTT5_RESPONSE_TOPIC &&
		    !mqtt_topic_name_ok((const char*)p.data, p.len))
			return false;
	}
	return offset == len;
}

bool
mqtt5_block(const u8* body, u32 len, u32* pos, const u8** props, u32* props_len)
{
	u32	n = 0;

	if (!read_varint(body, len, pos, &n) ||
	    n > len - *pos)
		return false;
	*props     = body + *pos;
	*props_len = n;
	*pos      += n;
	return true;
}

bool
mqtt5_parse_subscribe(u8 first, const u8* body, u32 len, mqtt_subscribe_t* out)
{
	const u8*	props = NULL;
	u32		props_len = 0;
	u32		pos = 2;

	memset(out, 0, sizeof(*out));
	if ((first != MQTT_SUBSCRIBE && first != MQTT_UNSUBSCRIBE) ||
	    len < 2)
		return false;
	out->unsubscribe = first == MQTT_UNSUBSCRIBE;
	out->packet_id   = (u16)((u32)body[0] << 8 | body[1]);
	if (out->packet_id == 0 ||
	    !mqtt5_block(body, len, &pos, &props, &props_len) ||
	    !mqtt5_properties_ok(props, props_len, out->unsubscribe ? MQTT5_IN_UNSUBSCRIBE : MQTT5_IN_SUBSCRIBE))
		return false;
	out->list     = body + pos;
	out->list_len = len - pos;
	while (pos < len)
	{
		const u8*	filter;
		u32		n;

		if (!read_bytes(body, len, &pos, &filter, &n))
			return false;
		if (!out->unsubscribe)
		{
			u8	options;

			if (pos >= len)
				return false;
			options = body[pos++];
			if ((options & 0xC0) ||
			    (options & 0x03) == 3 ||
			    (options & MQTT5_RETAIN_HANDLING) == MQTT5_RETAIN_HANDLING)
				return false;
		}
		out->count++;
	}
	return out->count > 0;
}

bool
mqtt5_parse_ack(u8 first, u8 type, const u8* body, u32 len, u16* packet_id, u8* reason)
{
	const u8*	props = NULL;
	u32		props_len = 0;
	u32		pos = 3;

	if (first != type ||
	    len < 2)
		return false;
	*packet_id = (u16)((u32)body[0] << 8 | body[1]);
	*reason    = len > 2 ? body[2] : MQTT5_SUCCESS;
	if (len > 3 &&
	    (!mqtt5_block(body, len, &pos, &props, &props_len) ||
	     pos != len ||
	     !mqtt5_properties_ok(props, props_len, MQTT5_IN_ACK)))
		return false;
	return *packet_id != 0;
}

u32
mqtt5_forwarded(const u8* props, u32 len, u32 now_s, u8* out)
{
	mqtt5_property_t	p;
	u32			offset = 0;
	u32			n = 0;

	while (mqtt5_property_next(props, len, &offset, &p))
	{
		if (!(ALLOWED[MQTT5_IN_PUBLISH] & BIT_OF(p.id)))
			continue;
		memcpy(out + n, props + p.start, p.size);
		if (p.id == MQTT5_MESSAGE_EXPIRY)
			put32(out + n + 1, p.number > UINT32_MAX - now_s ? UINT32_MAX : now_s + p.number);
		n += p.size;
	}
	return n;
}

u32
mqtt5_message(u8* out, u32 cap, const char* topic, const u8* props, u32 props_len, const u8* payload,
	      u32 payload_len, bool retain)
{
	u32	topic_len = (u32)strlen(topic);
	u8	size[4];
	u32	size_len = mqtt_varint(props_len, size);
	u32	body = 2 + topic_len + size_len + props_len + payload_len;
	u32	len = 0;

	if (5 + body > cap)
		return 0;
	out[len++] = (u8)(MQTT_PUBLISH | (retain ? 1 : 0));
	len += mqtt_varint(body, out + len);
	mqtt_string(out, &len, topic, topic_len);
	memcpy(out + len, size, size_len);
	len += size_len;
	if (props_len > 0)
		memcpy(out + len, props, props_len);
	len += props_len;
	if (payload_len > 0)
		memcpy(out + len, payload, payload_len);
	return len + payload_len;
}

bool
mqtt5_message_parse(const u8* frame, u32 len, mqtt_publish_t* out, const u8** props, u32* props_len)
{
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u32		pos = 0;
	u8		first = 0;

	if (mqtt_packet_split(frame, len, &first, &body, &body_len, &used) != 1 ||
	    !mqtt_parse_publish(first, body, body_len, out) ||
	    !mqtt5_block(out->payload, out->payload_len, &pos, props, props_len))
		return false;
	out->payload     += pos;
	out->payload_len -= pos;
	return true;
}

bool
mqtt5_message_expired(const u8* frame, u32 len, u32 now_s)
{
	mqtt_publish_t		p;
	mqtt5_property_t	expiry;
	const u8*		props = NULL;
	u32			props_len = 0;

	return mqtt5_message_parse(frame, len, &p, &props, &props_len) &&
	       mqtt5_property_find(props, props_len, MQTT5_MESSAGE_EXPIRY, &expiry) &&
	       expiry.number <= now_s;
}

u32
mqtt5_publish_wire(const u8* frame, u32 len, u8* out, u32 cap, bool v5, u32 now_s, bool started)
{
	mqtt_publish_t		p;
	mqtt5_property_t	expiry;
	const u8*		props = NULL;
	u32			props_len = 0;
	u32			left = 0;
	u8			size[4];
	u32			size_len;
	u32			body;
	u32			n = 0;
	bool			expires;

	if (!mqtt5_message_parse(frame, len, &p, &props, &props_len))
		return 0;
	expires = mqtt5_property_find(props, props_len, MQTT5_MESSAGE_EXPIRY, &expiry);
	if (expires)
	{
		if (expiry.number <= now_s &&
		    !started)
			return 0;
		left = expiry.number > now_s ? expiry.number - now_s : 1;
	}
	size_len = mqtt_varint(props_len, size);
	body     = 2 + p.topic_len + (p.qos > 0 ? 2 : 0) + (v5 ? size_len + props_len : 0) + p.payload_len;
	if (5 + body > cap)
		return 0;
	out[n++] = frame[0];
	n += mqtt_varint(body, out + n);
	mqtt_string(out, &n, (const char*)p.topic, p.topic_len);
	if (p.qos > 0)
	{
		out[n++] = (u8)(p.packet_id >> 8);
		out[n++] = (u8)p.packet_id;
	}
	if (v5)
	{
		memcpy(out + n, size, size_len);
		n += size_len;
		memcpy(out + n, props, props_len);
		if (expires)
			put32(out + n + expiry.start + 1, left);
		n += props_len;
	}
	memcpy(out + n, p.payload, p.payload_len);
	return n + p.payload_len;
}
