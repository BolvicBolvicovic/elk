/**
 * @file
 * @brief MQTT 3.1.1 wire helpers (see util/mqtt_wire.h).
 */
#include "util/mqtt_wire.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

u32
mqtt_varint(u32 len, u8 out[4])
{
	u32	n = 0;

	do
	{
		u8	byte = len % 128;

		len /= 128;
		if (len > 0)
			byte |= 0x80;
		out[n++] = byte;
	} while (len > 0);
	return n;
}

void
mqtt_string(u8* frame, u32* len, const char* text, u32 n)
{
	frame[(*len)++] = (u8)(n >> 8);
	frame[(*len)++] = (u8)n;
	memcpy(frame + *len, text, n);
	*len += n;
}

u32
mqtt_text_bool(char* out, u32 cap, bool value)
{
	return (u32)snprintf(out, cap, "%s", value ? "true" : "false");
}

u32
mqtt_text_int(char* out, u32 cap, s64 value)
{
	return (u32)snprintf(out, cap, "%lld", (long long)value);
}

u32
mqtt_text_uint(char* out, u32 cap, u64 value)
{
	return (u32)snprintf(out, cap, "%llu", (unsigned long long)value);
}

void
mqtt_float_text(char* out, u32 cap, f64 value, bool as_float32)
{
	int	max = as_float32 ? 9 : 17;

	for (int precision = 1; precision <= max; precision++)
	{
		snprintf(out, cap, "%.*g", precision, value);
		if (as_float32 ? (float)strtof(out, NULL) == (float)value
			       : strtod(out, NULL) == value)
			return;
	}
}

u32
mqtt_connect_frame(u8* out, u32 cap, const char* client_id, const char* username, const char* password,
		   u16 keepalive_s, const char* will_topic, const char* will_message, bool will_retain)
{
	u32	will_len = will_topic ? (u32)strlen(will_topic) : 0;
	u32	message_len = will_len && will_message ? (u32)strlen(will_message) : 0;
	u32	id_len = (u32)strlen(client_id);
	u32	user_len = username ? (u32)strlen(username) : 0;
	u32	pass_len = password ? (u32)strlen(password) : 0;
	u32	remaining = 10 + 2 + id_len;
	u8	flags = 0x02;			/* clean session */
	u32	len = 0;

	if (id_len > MQTT_ID_MAX ||
	    user_len > MQTT_CREDENTIAL_MAX ||
	    pass_len > MQTT_CREDENTIAL_MAX ||
	    (pass_len > 0 && user_len == 0) ||	/* 3.1.1: a password needs a user name */
	    mqtt_will_error(will_topic, will_message))
		return 0;
	if (will_len > 0)
	{
		flags |= 0x04 | (will_retain ? 0x20 : 0);
		remaining += 2 + will_len + 2 + message_len;
	}
	if (user_len > 0)
	{
		flags |= 0x80;
		remaining += 2 + user_len;
	}
	if (pass_len > 0)
	{
		flags |= 0x40;
		remaining += 2 + pass_len;
	}
	if (1 + 4 + remaining > cap)
		return 0;
	out[len++] = MQTT_CONNECT;
	len += mqtt_varint(remaining, out + len);
	out[len++] = 0;
	out[len++] = 4;
	memcpy(out + len, "MQTT", 4);
	len += 4;
	out[len++] = 4;			/* protocol level 4: MQTT 3.1.1 */
	out[len++] = flags;
	out[len++] = (u8)(keepalive_s >> 8);
	out[len++] = (u8)keepalive_s;
	mqtt_string(out, &len, client_id, id_len);
	if (will_len > 0)
	{
		mqtt_string(out, &len, will_topic, will_len);
		mqtt_string(out, &len, will_message ? will_message : "", message_len);
	}
	if (user_len > 0)
		mqtt_string(out, &len, username, user_len);
	if (pass_len > 0)
		mqtt_string(out, &len, password, pass_len);
	return len;
}

const char*
mqtt_will_error(const char* topic, const char* message)
{
	size_t	topic_len = topic ? strlen(topic) : 0;

	if (topic_len == 0)
		return message && message[0] ? "an MQTT will message needs a will topic" : NULL;
	if (topic_len > MQTT_TOPIC_MAX ||
	    !mqtt_topic_name_ok(topic, (u32)topic_len))
		return "an MQTT will topic is 1 to 255 bytes with no wildcard";
	if (message &&
	    strlen(message) > MQTT_WILL_MESSAGE_MAX)
		return "an MQTT will message is at most 128 bytes";
	return NULL;
}

const char*
mqtt_login_error(const char* username, const char* password)
{
	size_t	user_len = username ? strlen(username) : 0;
	size_t	pass_len = password ? strlen(password) : 0;

	if (user_len > MQTT_CREDENTIAL_MAX ||
	    pass_len > MQTT_CREDENTIAL_MAX)
		return "an MQTT user name and password are at most 127 bytes";
	if (pass_len > 0 &&
	    user_len == 0)
		return "an MQTT password needs a user name";
	return NULL;
}

const char*
mqtt_connack_text(u8 code)
{
	switch (code)
	{
	case 1: return "unacceptable protocol version";
	case 2: return "client id rejected";
	case 3: return "server unavailable";
	case 4: return "bad user name or password";
	case 5: return "not authorized";
	default: return "unknown";
	}
}

u32
mqtt_publish_frame(u8* out, u32 cap, const char* topic, const u8* payload, u32 payload_len, bool retain)
{
	u32	topic_len = (u32)strlen(topic);
	u32	len = 0;

	if (5 + 2 + topic_len + payload_len > cap)
		return 0;
	out[len++] = (u8)(MQTT_PUBLISH | (retain ? 1 : 0));
	len += mqtt_varint(2 + topic_len + payload_len, out + len);
	mqtt_string(out, &len, topic, topic_len);
	memcpy(out + len, payload, payload_len);
	return len + payload_len;
}

u32
mqtt_publish_set_qos(u8* frame, u32 len, u32 cap, u8 qos, u16 packet_id)
{
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u8		first = 0;
	u8		head[4];
	u32		old_start;
	u32		new_start;
	u32		at;
	u32		n;

	if (qos == 0)
		return len;
	if (qos > 2 ||
	    mqtt_packet_split(frame, len, &first, &body, &body_len, &used) != 1 ||
	    (first & 0xF6) != MQTT_PUBLISH ||
	    body_len < 2)
		return 0;
	at = 2 + ((u32)body[0] << 8 | body[1]);		/* where the packet id goes, in the body */
	n  = mqtt_varint(body_len + 2, head);
	if (at > body_len ||
	    1 + n + body_len + 2 > cap)
		return 0;
	old_start = (u32)(body - frame);
	new_start = 1 + n;
	/* The payload first: it moves the furthest, and the topic does not reach into its old place. */
	memmove(frame + new_start + at + 2, frame + old_start + at, body_len - at);
	memmove(frame + new_start, frame + old_start, at);
	memcpy(frame + 1, head, n);
	frame[0]                  = (u8)(first | (qos << 1));
	frame[new_start + at]     = (u8)(packet_id >> 8);
	frame[new_start + at + 1] = (u8)packet_id;
	return 1 + n + body_len + 2;
}

void
mqtt_publish_set_id(u8* frame, u32 len, u16 packet_id)
{
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u8		first = 0;
	u32		at;

	if (mqtt_packet_split(frame, len, &first, &body, &body_len, &used) != 1 ||
	    (first & 0xF0) != MQTT_PUBLISH ||
	    (first & 0x06) == 0 ||
	    body_len < 2)
		return;
	at = 2 + ((u32)body[0] << 8 | body[1]);
	if (at + 2 > body_len)
		return;
	at += (u32)(body - frame);
	frame[at]     = (u8)(packet_id >> 8);
	frame[at + 1] = (u8)packet_id;
}

u32
mqtt_subscribe_frame(u8* out, u32 cap, u16 packet_id, const char* topic, bool unsubscribe)
{
	u32	topic_len = (u32)strlen(topic);
	u32	len = 0;

	if (5 + 2 + 2 + topic_len + 1 > cap)
		return 0;
	out[len++] = unsubscribe ? MQTT_UNSUBSCRIBE : MQTT_SUBSCRIBE;
	len += mqtt_varint(2 + 2 + topic_len + (unsubscribe ? 0 : 1), out + len);
	out[len++] = (u8)(packet_id >> 8);
	out[len++] = (u8)packet_id;
	mqtt_string(out, &len, topic, topic_len);
	if (!unsubscribe)
		out[len++] = 0;		/* requested QoS 0 */
	return len;
}

int
mqtt_packet_split(const u8* buf, u32 len, u8* first, const u8** body, u32* body_len, u32* used)
{
	u32	n = 0;
	u32	mult = 1;
	u32	i = 1;

	if (len < 2)
		return 0;
	for (;;)
	{
		if (i >= len)
			return 0;
		n += (u32)(buf[i] & 0x7F) * mult;
		i++;
		if (!(buf[i - 1] & 0x80))
			break;
		if (i == 5)
			return -1;
		mult *= 128;
	}
	if (i + n > len)
		return 0;
	*first    = buf[0];
	*body     = buf + i;
	*body_len = n;
	*used     = i + n;
	return 1;
}

bool
mqtt_topic_match(const char* filter, const char* topic)
{
	if (topic[0] == '$' &&
	    (filter[0] == '+' || filter[0] == '#'))
		return false;
	for (;;)
	{
		if (filter[0] == '#')
			return filter[1] == '\0';
		if (filter[0] == '+')
		{
			if (filter[1] != '\0' &&
			    filter[1] != '/')
				return false;
			while (*topic != '\0' &&
			       *topic != '/')
				topic++;
			filter++;
			continue;
		}
		if (filter[0] == '/' &&
		    filter[1] == '#' &&
		    filter[2] == '\0' &&
		    topic[0] == '\0')
			return true;	/* "a/#" matches "a" too */
		if (filter[0] != topic[0])
			return false;
		if (filter[0] == '\0')
			return true;
		filter++;
		topic++;
	}
}

/* Whether the n bytes are UTF-8 as MQTT 3.1.1 wants it: well formed (no overlong form, no surrogate,
 * nothing above U+10FFFF) and without U+0000. */
static bool
utf8_ok(const u8* s, u32 n)
{
	for (u32 i = 0; i < n;)
	{
		u8	c = s[i];
		u32	extra;
		u32	cp;

		if (c == 0)
			return false;
		if (c < 0x80)
		{
			i++;
			continue;
		}
		if (c >= 0xC2 && c <= 0xDF)
		{
			extra = 1;
			cp = c & 0x1F;
		}
		else if (c >= 0xE0 && c <= 0xEF)
		{
			extra = 2;
			cp = c & 0x0F;
		}
		else if (c >= 0xF0 && c <= 0xF4)
		{
			extra = 3;
			cp = c & 0x07;
		}
		else
			return false;
		if (extra >= n - i)
			return false;
		for (u32 k = 1; k <= extra; k++)
		{
			if ((s[i + k] & 0xC0) != 0x80)
				return false;
			cp = (cp << 6) | (s[i + k] & 0x3F);
		}
		if ((extra == 2 && cp < 0x800) ||
		    (extra == 3 && (cp < 0x10000 || cp > 0x10FFFF)) ||
		    (cp >= 0xD800 && cp <= 0xDFFF))
			return false;
		i += extra + 1;
	}
	return true;
}

/* Reads a length-prefixed field at *pos of the body; with utf8, it must be a valid MQTT string. */
static bool
read_field(const u8* body, u32 len, u32* pos, bool utf8, const u8** out, u32* out_len)
{
	u32	n;

	if (len - *pos < 2)
		return false;
	n = ((u32)body[*pos] << 8) | body[*pos + 1];
	if (n > len - *pos - 2)
		return false;
	*out     = body + *pos + 2;
	*out_len = n;
	*pos    += 2 + n;
	return !utf8 || utf8_ok(*out, n);
}

/* The property block of MQTT 5 at *pos: its length as a variable byte integer and the bytes. */
static bool
read_block(const u8* body, u32 len, u32* pos, const u8** out, u32* out_len)
{
	u32	n = 0;

	for (u32 i = 0; i < 4 && *pos < len; i++)
	{
		u8	byte = body[(*pos)++];

		n |= (u32)(byte & 0x7F) << (7 * i);
		if (byte & 0x80)
			continue;
		if (n > len - *pos)
			return false;
		*out     = body + *pos;
		*out_len = n;
		*pos    += n;
		return true;
	}
	return false;
}

bool
mqtt_parse_connect(u8 first, const u8* body, u32 len, mqtt_connect_t* out)
{
	const u8*	name;
	u32		name_len;
	u32		pos = 0;
	u8		flags;

	memset(out, 0, sizeof(*out));
	if (first != MQTT_CONNECT ||
	    !read_field(body, len, &pos, true, &name, &name_len) ||
	    name_len != 4 ||
	    memcmp(name, "MQTT", 4) != 0 ||
	    len - pos < 4)
		return false;
	out->level         = body[pos];
	flags              = body[pos + 1];
	out->keepalive_s   = (u16)(((u32)body[pos + 2] << 8) | body[pos + 3]);
	pos               += 4;
	if (out->level == 5 &&
	    !read_block(body, len, &pos, &out->props, &out->props_len))
		return false;
	out->clean_session = (flags & 0x02) != 0;
	out->has_will      = (flags & 0x04) != 0;
	out->will_qos      = (flags >> 3) & 3;
	out->will_retain   = (flags & 0x20) != 0;
	out->has_password  = (flags & 0x40) != 0;
	out->has_username  = (flags & 0x80) != 0;
	if ((flags & 0x01) != 0 ||				/* reserved */
	    out->will_qos == 3 ||
	    (!out->has_will && (out->will_qos != 0 || out->will_retain)) ||
	    (out->has_password && !out->has_username && out->level != 5) ||	/* 3.1.1: a password needs a user name */
	    !read_field(body, len, &pos, true, &out->client_id, &out->client_id_len))
		return false;
	if (out->has_will &&
	    out->level == 5 &&
	    !read_block(body, len, &pos, &out->will_props, &out->will_props_len))
		return false;
	if (out->has_will &&
	    (!read_field(body, len, &pos, true, &out->will_topic, &out->will_topic_len) ||
	     !mqtt_topic_name_ok((const char*)out->will_topic, out->will_topic_len) ||
	     !read_field(body, len, &pos, false, &out->will_message, &out->will_message_len)))
		return false;
	if (out->has_username &&
	    !read_field(body, len, &pos, true, &out->username, &out->username_len))
		return false;
	if (out->has_password &&
	    !read_field(body, len, &pos, false, &out->password, &out->password_len))
		return false;
	return pos == len;
}

bool
mqtt_parse_publish(u8 first, const u8* body, u32 len, mqtt_publish_t* out)
{
	u32	pos = 0;

	memset(out, 0, sizeof(*out));
	if ((first & 0xF0) != MQTT_PUBLISH)
		return false;
	out->qos    = (first >> 1) & 3;
	out->dup    = (first & 0x08) != 0;
	out->retain = (first & 0x01) != 0;
	if (out->qos == 3 ||
	    (out->qos == 0 && out->dup) ||
	    !read_field(body, len, &pos, true, &out->topic, &out->topic_len) ||
	    !mqtt_topic_name_ok((const char*)out->topic, out->topic_len))
		return false;
	if (out->qos > 0)
	{
		if (len - pos < 2)
			return false;
		out->packet_id = (u16)(((u32)body[pos] << 8) | body[pos + 1]);
		pos += 2;
		if (out->packet_id == 0)
			return false;
	}
	out->payload     = body + pos;
	out->payload_len = len - pos;
	return true;
}

bool
mqtt_parse_subscribe(u8 first, const u8* body, u32 len, mqtt_subscribe_t* out)
{
	u32	pos = 2;

	memset(out, 0, sizeof(*out));
	if ((first != MQTT_SUBSCRIBE && first != MQTT_UNSUBSCRIBE) ||
	    len < 2)
		return false;
	out->unsubscribe = first == MQTT_UNSUBSCRIBE;
	out->packet_id   = (u16)(((u32)body[0] << 8) | body[1]);
	out->list        = body + 2;
	out->list_len    = len - 2;
	if (out->packet_id == 0)
		return false;
	while (pos < len)
	{
		const u8*	filter;
		u32		n;

		if (!read_field(body, len, &pos, true, &filter, &n))
			return false;
		if (!out->unsubscribe)
		{
			if (pos >= len ||
			    body[pos] > 2)
				return false;
			pos++;
		}
		out->count++;
	}
	return out->count > 0;
}

bool
mqtt_parse_ack(u8 first, u8 type, const u8* body, u32 len, u16* packet_id)
{
	if (first != type ||
	    len != 2)
		return false;
	*packet_id = (u16)(((u32)body[0] << 8) | body[1]);
	return *packet_id != 0;
}

bool
mqtt_filter_next(const mqtt_subscribe_t* sub, u32* offset, mqtt_filter_t* out)
{
	if (!read_field(sub->list, sub->list_len, offset, false, &out->filter, &out->filter_len))
		return false;
	out->qos = 0;
	if (!sub->unsubscribe)
	{
		if (*offset >= sub->list_len)
			return false;
		out->qos = sub->list[(*offset)++];
	}
	return true;
}

u32
mqtt_connack_frame(u8* out, u32 cap, bool session_present, u8 code)
{
	if (cap < 4)
		return 0;
	out[0] = MQTT_CONNACK;
	out[1] = 2;
	out[2] = session_present ? 1 : 0;
	out[3] = code;
	return 4;
}

u32
mqtt_suback_frame(u8* out, u32 cap, u16 packet_id, const u8* codes, u32 count)
{
	u32	len = 0;

	if (count == 0 ||
	    count > 127 - 2 ||		/* one length byte: a longer list is not built */
	    cap < 4 + count)
		return 0;
	out[len++] = MQTT_SUBACK;
	out[len++] = (u8)(2 + count);
	out[len++] = (u8)(packet_id >> 8);
	out[len++] = (u8)packet_id;
	memcpy(out + len, codes, count);
	return len + count;
}

u32
mqtt_unsuback_frame(u8* out, u32 cap, u16 packet_id)
{
	return mqtt_puback_frame(out, cap, MQTT_UNSUBACK, packet_id);
}

u32
mqtt_puback_frame(u8* out, u32 cap, u8 type, u16 packet_id)
{
	if (cap < 4)
		return 0;
	out[0] = type;
	out[1] = 2;
	out[2] = (u8)(packet_id >> 8);
	out[3] = (u8)packet_id;
	return 4;
}

u32
mqtt_pingresp_frame(u8* out, u32 cap)
{
	if (cap < 2)
		return 0;
	out[0] = MQTT_PINGRESP;
	out[1] = 0;
	return 2;
}

bool
mqtt_topic_name_ok(const char* topic, u32 n)
{
	if (n == 0 ||
	    n > MQTT_TOPIC_MAX ||
	    !utf8_ok((const u8*)topic, n))
		return false;
	for (u32 i = 0; i < n; i++)
	{
		if (topic[i] == '+' ||
		    topic[i] == '#')
			return false;
	}
	return true;
}

bool
mqtt_filter_ok(const char* filter, u32 n)
{
	u32	level = 0;			/* start of the current level */

	if (n == 0 ||
	    n > MQTT_TOPIC_MAX ||
	    !utf8_ok((const u8*)filter, n))
		return false;
	for (u32 i = 0; i <= n; i++)
	{
		u32	size;

		if (i < n &&
		    filter[i] != '/')
			continue;
		size = i - level;
		for (u32 k = level; k < i; k++)
		{
			if (filter[k] == '#' &&
			    (size != 1 || i != n))	/* # alone, and the last level */
				return false;
			if (filter[k] == '+' &&
			    size != 1)
				return false;
		}
		level = i + 1;
	}
	return true;
}

const char	mqtt_payload_no_room[] = "does not fit the text buffer";

/* Whether the whole number sign/mag lies in the range of an integer type. */
static bool
integer_fits(elk_value_type_t type, bool neg, u64 mag)
{
	switch (type)
	{
		case ELK_TYPE_U16:	return !neg && mag <= 0xFFFF;
		case ELK_TYPE_S16:	return mag <= (neg ? 0x8000u : 0x7FFFu);
		case ELK_TYPE_U32:	return !neg && mag <= 0xFFFFFFFFu;
		case ELK_TYPE_S32:	return mag <= (neg ? 0x80000000u : 0x7FFFFFFFu);
		case ELK_TYPE_U64:	return !neg;
		case ELK_TYPE_S64:	return mag <= (neg ? (u64)1 << 63 : ((u64)1 << 63) - 1);
		case ELK_TYPE_F32:
		case ELK_TYPE_F64:
		case ELK_TYPE_BOOL:
		case ELK_TYPE_STRING:
		default:		return false;
	}
}

const char*
mqtt_payload_parse(elk_value_type_t type, const u8* payload, u32 n, elk_value_t* value)
{
	char	text[64];
	char*	end = NULL;
	bool	neg = false;
	u64	mag = 0;

	if (type == ELK_TYPE_STRING)
	{
		if (!value->text ||
		    n + 1 > value->text_capacity)
			return mqtt_payload_no_room;
		memcpy(value->text, payload, n);
		value->text[n] = '\0';
		value->type = ELK_TYPE_STRING;
		return NULL;
	}
	if (n == 0 ||
	    n >= sizeof(text))
		return "is not a number or bool of at most 63 bytes";
	memcpy(text, payload, n);
	text[n] = '\0';
	memset(&value->value, 0, sizeof(value->value));
	value->type = type;
	if (type == ELK_TYPE_BOOL)
	{
		if (strcmp(text, "true") != 0 && strcmp(text, "1") != 0 &&
		    strcmp(text, "false") != 0 && strcmp(text, "0") != 0)
			return "is not a bool (true, false, 1 or 0)";
		value->value.as_bool = text[0] == 't' || text[0] == '1';
		return NULL;
	}
	if (type == ELK_TYPE_F32 ||
	    type == ELK_TYPE_F64)
	{
		double	d = strtod(text, &end);

		if (end == text ||
		    *end != '\0')
			return "is not a number";
		if (type == ELK_TYPE_F32)
			value->value.as_f32 = (float)d;
		else
			value->value.as_f64 = d;
		return NULL;
	}
	neg = text[0] == '-';
	if (text[neg] < '0' ||
	    text[neg] > '9')
		return "is not a whole number";
	for (const char* d = text + neg; *d; d++)
	{
		if (*d < '0' ||
		    *d > '9' ||
		    mag > (UINT64_MAX - (u64)(*d - '0')) / 10)
			return "is not a whole number in the range of the type";
		mag = mag * 10 + (u64)(*d - '0');
	}
	if (!integer_fits(type, neg, mag))
		return "is not a whole number in the range of the type";
	{
		s64	s = (s64)(neg ? (u64)0 - mag : mag);

		switch (type)
		{
			case ELK_TYPE_U16:	value->value.as_u16 = (u16)mag; break;
			case ELK_TYPE_S16:	value->value.as_s16 = (s16)s; break;
			case ELK_TYPE_U32:	value->value.as_u32 = (u32)mag; break;
			case ELK_TYPE_S32:	value->value.as_s32 = (s32)s; break;
			case ELK_TYPE_U64:	value->value.as_u64 = mag; break;
			case ELK_TYPE_S64:	value->value.as_s64 = s; break;
			case ELK_TYPE_F32:
			case ELK_TYPE_F64:
			case ELK_TYPE_BOOL:
			case ELK_TYPE_STRING:
			default:		break;
		}
	}
	return NULL;
}
