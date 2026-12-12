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
mqtt_connect_frame(u8* out, const char* client_id, u16 keepalive_s)
{
	u32	id_len = (u32)strlen(client_id);
	u32	len = 0;

	if (id_len > 64)
		return 0;
	out[len++] = MQTT_CONNECT;
	len += mqtt_varint(10 + 2 + id_len, out + len);	/* variable header plus the client-id string */
	out[len++] = 0;
	out[len++] = 4;
	memcpy(out + len, "MQTT", 4);
	len += 4;
	out[len++] = 4;			/* protocol level 4: MQTT 3.1.1 */
	out[len++] = 0x02;		/* clean session */
	out[len++] = (u8)(keepalive_s >> 8);
	out[len++] = (u8)keepalive_s;
	mqtt_string(out, &len, client_id, id_len);
	return len;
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
