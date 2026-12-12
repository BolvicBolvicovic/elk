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
		   u16 keepalive_s)
{
	u32	id_len = (u32)strlen(client_id);
	u32	user_len = username ? (u32)strlen(username) : 0;
	u32	pass_len = password ? (u32)strlen(password) : 0;
	u32	remaining = 10 + 2 + id_len;
	u8	flags = 0x02;			/* clean session */
	u32	len = 0;

	if (id_len > MQTT_ID_MAX ||
	    user_len > MQTT_CREDENTIAL_MAX ||
	    pass_len > MQTT_CREDENTIAL_MAX ||
	    (pass_len > 0 && user_len == 0))	/* 3.1.1: a password needs a user name */
		return 0;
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
	if (user_len > 0)
		mqtt_string(out, &len, username, user_len);
	if (pass_len > 0)
		mqtt_string(out, &len, password, pass_len);
	return len;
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
