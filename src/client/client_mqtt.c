/**
 * @file
 * @brief MQTT 3.1.1 client calls over the stream of a client (see client/client.h): read the
 *        retained value of a topic, publish a value.
 */
#include "client/client.h"
#include "os/os_time.h"
#include "util/mqtt_wire.h"
#include <string.h>

/** @brief The largest packet handled in either direction. */
enum
{
	PACKET_MAX = 512,
};

/** @brief Takes the next whole packet off the stream into @p body (type and flags in @p first). */
static elk_result_t
next_packet(client_t* c, u64 deadline, u8* first, u8 body[PACKET_MAX], u32* body_len)
{
	client_mqtt_t*	m = client_mqtt_state(c);

	for (;;)
	{
		const u8*	at = NULL;
		u32		used = 0;
		u32		got = 0;
		elk_result_t	st;
		int		split = mqtt_packet_split(m->rx, m->rx_len, first, &at, body_len, &used);

		if (split < 0 ||
		    (split == 0 && m->rx_len == sizeof(m->rx)))
		{
			client_stream_close(c);
			client_set_error(c, "the broker sent a malformed or oversized packet (at most %d bytes are handled)", PACKET_MAX);
			return ELK_ERR_FRAME;
		}
		if (split == 1)
		{
			memcpy(body, at, *body_len);
			memmove(m->rx, m->rx + used, m->rx_len - used);
			m->rx_len -= used;
			return ELK_OK;
		}
		st = client_stream_recv(c, m->rx + m->rx_len, (u32)sizeof(m->rx) - m->rx_len, &got, deadline);
		if (st != ELK_OK)
			return st;
		m->rx_len += got;
	}
}

/** @brief Connects and sends CONNECT unless the session is up; waits for a CONNACK that accepts. */
static elk_result_t
session_up(client_t* c, u64 deadline)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	u8		frame[80];
	u8		body[PACKET_MAX];
	u8		first = 0;
	u32		len = 0;
	elk_result_t	st;

	if (m->up)
		return ELK_OK;
	st = client_connect(c);
	if (st != ELK_OK)
		return st;
	m->rx_len = 0;
	len = mqtt_connect_frame(frame, m->id, 0);
	st = client_stream_send(c, frame, len, deadline);
	if (st != ELK_OK)
		return st;
	st = next_packet(c, deadline, &first, body, &len);
	if (st != ELK_OK)
		return st;
	if ((first & 0xF0) != MQTT_CONNACK ||
	    len < 2)
	{
		client_stream_close(c);
		client_set_error(c, "the broker did not answer CONNECT with a CONNACK");
		return ELK_ERR_FRAME;
	}
	if (body[1] != 0)
	{
		client_stream_close(c);
		client_set_error(c, "the broker refused the connection (return code %u)", body[1]);
		return ELK_ERR_IO;
	}
	m->up = true;
	return ELK_OK;
}

/** @brief True for a topic a client can name: 1 to MQTT_TOPIC_MAX bytes, no wildcards, no NUL. */
static bool
topic_valid(const char* topic)
{
	size_t	n = topic ? strlen(topic) : 0;

	return n >= 1 &&
	       n <= MQTT_TOPIC_MAX &&
	       !strpbrk(topic, "#+");
}

/** @brief Sends @p frame and a PINGREQ, then reads packets until the PINGRESP; @p on_packet sees each. */
typedef void	(*packet_fn)(void* user, u8 first, const u8* body, u32 len);

static elk_result_t
exchange(client_t* c, u64 deadline, const u8* frame, u32 frame_len, packet_fn on_packet, void* user)
{
	static const u8	PING[] = { MQTT_PINGREQ, 0x00 };
	u8		out[PACKET_MAX + 2];
	u8		body[PACKET_MAX];
	u8		first = 0;
	u32		len = 0;
	elk_result_t	st;

	memcpy(out, frame, frame_len);
	memcpy(out + frame_len, PING, sizeof(PING));
	st = client_stream_send(c, out, frame_len + (u32)sizeof(PING), deadline);
	while (st == ELK_OK)
	{
		st = next_packet(c, deadline, &first, body, &len);
		if (st != ELK_OK)
			break;
		if ((first & 0xF0) == MQTT_PINGRESP)
			return ELK_OK;
		on_packet(user, first, body, len);
	}
	return st;
}

/** @brief What read() collects from the packets after the SUBSCRIBE. */
typedef struct sub_state_t
{
	const char*	topic;
	u16		packet_id;
	u8*		payload;
	u32		cap;
	u32		len;
	bool		have;
	bool		refused;
	bool		too_big;
} sub_state_t;

static void
on_subscribed(void* user, u8 first, const u8* body, u32 len)
{
	sub_state_t*	s = user;

	if ((first & 0xF0) == MQTT_SUBACK &&
	    len >= 3 &&
	    ((u32)body[0] << 8 | body[1]) == s->packet_id &&
	    body[2] == 0x80)
		s->refused = true;
	if ((first & 0xF0) == MQTT_PUBLISH &&
	    len >= 2)
	{
		u32	topic_len = (u32)body[0] << 8 | body[1];
		u32	at = 2 + topic_len + (((first >> 1) & 3) ? 2 : 0);

		if (at > len ||
		    topic_len != strlen(s->topic) ||
		    memcmp(body + 2, s->topic, topic_len) != 0)
			return;
		if (len - at > s->cap)
		{
			s->too_big = true;
			return;
		}
		memcpy(s->payload, body + at, len - at);
		s->len  = len - at;
		s->have = true;
	}
}

static void
on_ignored(void* user, u8 first, const u8* body, u32 len)
{
	(void)user; (void)first; (void)body; (void)len;
}

static elk_result_t
read_once(client_t* c, const char* topic, u8* payload, u32 cap, u32* len)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	u64		deadline = os_now_ms() + client_timeout_ms(c);
	u8		frame[PACKET_MAX];
	sub_state_t	s = { .topic = topic, .payload = payload, .cap = cap };
	u32		n;
	elk_result_t	st = session_up(c, deadline);

	if (st != ELK_OK)
		return st;
	m->packet_id = (u16)(m->packet_id + 1 ? m->packet_id + 1 : 1);
	s.packet_id  = m->packet_id;
	n = mqtt_subscribe_frame(frame, sizeof(frame), s.packet_id, topic, false);
	st = exchange(c, deadline, frame, n, on_subscribed, &s);
	if (st != ELK_OK)
		return st;
	/* Leave nothing subscribed: the next read of the topic gets its retained message again. */
	m->packet_id = (u16)(m->packet_id + 1 ? m->packet_id + 1 : 1);
	n = mqtt_subscribe_frame(frame, sizeof(frame), m->packet_id, topic, true);
	if (exchange(c, deadline, frame, n, on_ignored, NULL) != ELK_OK)
		client_stream_close(c);
	if (s.refused)
	{
		client_set_error(c, "the broker refused to subscribe to '%s'", topic);
		return ELK_ERR_IO;
	}
	if (s.too_big)
	{
		client_set_error(c, "the payload of '%s' is larger than the %u-byte buffer", topic, cap);
		return ELK_ERR_INVALID;
	}
	if (!s.have)
	{
		client_set_error(c, "the broker holds no retained value for '%s'", topic);
		return ELK_ERR_NO_VALUE;
	}
	*len = s.len;
	return ELK_OK;
}

elk_result_t
client_mqtt_read(client_t* c, const char* topic, u8* payload, u32 cap, u32* len)
{
	bool		was_up;
	elk_result_t	st;

	if (!c ||
	    !payload ||
	    !len)
		return ELK_ERR_INVALID;
	if (!topic_valid(topic))
	{
		client_set_error(c, "an MQTT topic is 1 to %d bytes without wildcards", MQTT_TOPIC_MAX);
		return ELK_ERR_INVALID;
	}
	was_up = client_mqtt_state(c)->up;
	st = read_once(c, topic, payload, cap, len);
	/* A connection the broker closed since the last call: connect again once. */
	if (was_up &&
	    (st == ELK_ERR_IO || st == ELK_ERR_FRAME))
		st = read_once(c, topic, payload, cap, len);
	return st;
}

static elk_result_t
write_once(client_t* c, const char* topic, const u8* payload, u32 len)
{
	u64		deadline = os_now_ms() + client_timeout_ms(c);
	u8		frame[PACKET_MAX];
	u32		n;
	elk_result_t	st = session_up(c, deadline);

	if (st != ELK_OK)
		return st;
	n = mqtt_publish_frame(frame, sizeof(frame), topic, payload, len);
	if (n == 0)
	{
		client_set_error(c, "the topic and payload of a publish take at most %d bytes", PACKET_MAX);
		return ELK_ERR_INVALID;
	}
	return exchange(c, deadline, frame, n, on_ignored, NULL);
}

elk_result_t
client_mqtt_write(client_t* c, const char* topic, const u8* payload, u32 len)
{
	bool		was_up;
	elk_result_t	st;

	if (!c ||
	    (len && !payload))
		return ELK_ERR_INVALID;
	if (!topic_valid(topic))
	{
		client_set_error(c, "an MQTT topic is 1 to %d bytes without wildcards", MQTT_TOPIC_MAX);
		return ELK_ERR_INVALID;
	}
	was_up = client_mqtt_state(c)->up;
	st = write_once(c, topic, payload, len);
	if (was_up &&
	    (st == ELK_ERR_IO || st == ELK_ERR_FRAME))
		st = write_once(c, topic, payload, len);
	return st;
}
