/**
 * @file
 * @brief MQTT 3.1.1 client calls over the stream of a client (see client/client.h): read the
 *        retained value of a topic, publish a value, subscribe to topics into a mailbox.
 */
#include "client/client.h"
#include "client/mailbox.h"
#include "os/os_time.h"
#include "util/mqtt_wire.h"
#include <stdio.h>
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

/** @brief Delivers a received PUBLISH to the mailbox of every subscription whose filter matches its topic. */
static void
dispatch(client_t* c, u8 first, const u8* body, u32 len)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	char		topic[MAILBOX_TOPIC_MAX];
	u32		topic_len;
	u32		at;

	if ((first & 0xF0) != MQTT_PUBLISH ||
	    len < 2)
		return;
	topic_len = (u32)body[0] << 8 | body[1];
	at        = 2 + topic_len + (((first >> 1) & 3) ? 2 : 0);
	if (at > len ||
	    topic_len >= sizeof(topic))
		return;
	memcpy(topic, body + 2, topic_len);
	topic[topic_len] = '\0';
	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		if (m->subs[i].mb &&
		    mqtt_topic_match(m->subs[i].filter, topic))
			mailbox_push(m->subs[i].mb, topic, body + at, len - at, m->subs[i].type, os_now_ms());
	}
}

/** @brief Connects and sends CONNECT unless the session is up; waits for a CONNACK that accepts. */
static elk_result_t	resubscribe(client_t* c, u64 deadline);

static elk_result_t
session_up(client_t* c, u64 deadline)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	u8		frame[MQTT_CONNECT_MAX];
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
	len = mqtt_connect_frame(frame, sizeof(frame), m->id, m->username, m->password, 0, m->will_topic,
				 m->will_message, m->will_retain);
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
		client_set_error(c, "the broker refused the connection (return code %u: %s)", body[1],
			       mqtt_connack_text(body[1]));
		return ELK_ERR_IO;
	}
	m->up = true;
	return resubscribe(c, deadline);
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
		dispatch(c, first, body, len);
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

/** @brief Whether some subscription of the client has exactly this filter. */
static bool
filter_subscribed(const client_mqtt_t* m, const char* filter)
{
	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		if (m->subs[i].mb &&
		    strcmp(m->subs[i].filter, filter) == 0)
			return true;
	}
	return false;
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
	/* Leave nothing subscribed: the next read of the topic gets its retained message again. A
	 * filter the client is subscribed to stays subscribed. */
	if (!filter_subscribed(m, topic))
	{
		m->packet_id = (u16)(m->packet_id + 1 ? m->packet_id + 1 : 1);
		n = mqtt_subscribe_frame(frame, sizeof(frame), m->packet_id, topic, true);
		if (exchange(c, deadline, frame, n, on_ignored, NULL) != ELK_OK)
			client_stream_close(c);
	}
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

/** @brief Reads until the broker's @p type with @p packet_id arrives; other messages are delivered. */
static elk_result_t
await_ack(client_t* c, u64 deadline, u8 type, u16 packet_id)
{
	u8		body[PACKET_MAX];
	u8		first = 0;
	u32		len = 0;
	u16		id = 0;

	for (;;)
	{
		elk_result_t	st = next_packet(c, deadline, &first, body, &len);

		if (st != ELK_OK)
			return st;
		if (mqtt_parse_ack(first, type, body, len, &id) &&
		    id == packet_id)
			return ELK_OK;
		dispatch(c, first, body, len);
	}
}

/** @brief Sends a PUBLISH of QoS 1 or 2 and completes its exchange of acknowledgements. */
static elk_result_t
publish_acked(client_t* c, u64 deadline, const u8* frame, u32 len, u8 qos, u16 packet_id)
{
	u8		release[4];
	elk_result_t	st = client_stream_send(c, frame, len, deadline);

	if (st == ELK_OK)
		st = await_ack(c, deadline, qos == 1 ? MQTT_PUBACK : MQTT_PUBREC, packet_id);
	if (st != ELK_OK ||
	    qos == 1)
		return st;
	st = client_stream_send(c, release, mqtt_puback_frame(release, sizeof(release), MQTT_PUBREL, packet_id), deadline);
	if (st == ELK_OK)
		st = await_ack(c, deadline, MQTT_PUBCOMP, packet_id);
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
	client_mqtt_t*	m = client_mqtt_state(c);

	n = mqtt_publish_frame(frame, sizeof(frame), topic, payload, len, m->retain);
	if (n > 0 &&
	    m->qos > 0)
	{
		m->packet_id = (u16)(m->packet_id + 1 ? m->packet_id + 1 : 1);
		n = mqtt_publish_set_qos(frame, n, sizeof(frame), m->qos, m->packet_id);
	}
	if (n == 0)
	{
		client_set_error(c, "the topic and payload of a publish take at most %d bytes", PACKET_MAX);
		return ELK_ERR_INVALID;
	}
	if (m->qos > 0)
		return publish_acked(c, deadline, frame, n, m->qos, m->packet_id);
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

/** @brief What the packets after a SUBSCRIBE tell: whether the broker refused that packet id. */
typedef struct suback_t
{
	u16	packet_id;
	bool	refused;
} suback_t;

static void
on_suback(void* user, u8 first, const u8* body, u32 len)
{
	suback_t*	s = user;

	if ((first & 0xF0) == MQTT_SUBACK &&
	    len >= 3 &&
	    ((u32)body[0] << 8 | body[1]) == s->packet_id &&
	    body[2] == 0x80)
		s->refused = true;
}

/** @brief Sends a SUBSCRIBE of @p filter and takes what follows up to the PINGRESP (retained messages are delivered). */
static elk_result_t
send_subscribe(client_t* c, const char* filter, u64 deadline)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	u8		frame[PACKET_MAX];
	suback_t	s;
	u32		n;
	elk_result_t	st;

	m->packet_id = (u16)(m->packet_id + 1 ? m->packet_id + 1 : 1);
	s            = (suback_t){ .packet_id = m->packet_id };
	n            = mqtt_subscribe_frame(frame, sizeof(frame), s.packet_id, filter, false);
	if (n == 0)
	{
		client_set_error(c, "the topic filter is too long");
		return ELK_ERR_INVALID;
	}
	st = exchange(c, deadline, frame, n, on_suback, &s);
	if (st != ELK_OK)
		return st;
	if (s.refused)
	{
		client_set_error(c, "the broker refused to subscribe to '%s'", filter);
		return ELK_ERR_IO;
	}
	return ELK_OK;
}

/** @brief Subscribes again to every filter of the table (after a new connection). */
static elk_result_t
resubscribe(client_t* c, u64 deadline)
{
	client_mqtt_t*	m = client_mqtt_state(c);

	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		elk_result_t	st;
		bool		done = false;

		if (!m->subs[i].mb)
			continue;
		for (u32 j = 0; j < i; j++)	/* one SUBSCRIBE per filter */
			done = done || (m->subs[j].mb && strcmp(m->subs[j].filter, m->subs[i].filter) == 0);
		if (done)
			continue;
		st = send_subscribe(c, m->subs[i].filter, deadline);
		if (st != ELK_OK)
		{
			client_stream_close(c);
			return st;
		}
	}
	return ELK_OK;
}

/** @brief True for a topic filter a client can send: 1 to MQTT_TOPIC_MAX bytes without NUL; `+` and `#` allowed. */
static bool
filter_valid(const char* filter)
{
	size_t	n = filter ? strlen(filter) : 0;

	return n >= 1 &&
	       n <= MQTT_TOPIC_MAX;
}

elk_result_t
client_mqtt_subscribe(client_t* c, const char* filter, u8 type, mailbox_t* mb)
{
	client_mqtt_t*	m;
	client_sub_t*	slot = NULL;
	u64		deadline;
	elk_result_t	st;

	if (!c ||
	    !mb)
		return ELK_ERR_INVALID;
	m = client_mqtt_state(c);
	if (!filter_valid(filter))
	{
		client_set_error(c, "an MQTT topic filter is 1 to %d bytes", MQTT_TOPIC_MAX);
		return ELK_ERR_INVALID;
	}
	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		if (m->subs[i].mb == mb &&
		    strcmp(m->subs[i].filter, filter) == 0)
		{
			m->subs[i].type = type;
			return ELK_OK;
		}
		if (!m->subs[i].mb &&
		    !slot)
			slot = &m->subs[i];
	}
	if (!slot)
	{
		client_set_error(c, "a client holds at most %d subscriptions", CLIENT_SUBS_MAX);
		return ELK_ERR_INVALID;
	}
	if (!mailbox_attach(mb, c))
	{
		client_set_error(c, "a mailbox is fed by at most %d clients", MAILBOX_CLIENTS_MAX);
		return ELK_ERR_INVALID;
	}
	deadline = os_now_ms() + client_timeout_ms(c);
	st       = session_up(c, deadline);
	if (st == ELK_OK)
	{
		snprintf(slot->filter, sizeof(slot->filter), "%s", filter);
		slot->type = type;
		slot->mb   = mb;
		st         = send_subscribe(c, filter, deadline);
		if (st != ELK_OK)
		{
			slot->mb = NULL;
			if (st != ELK_ERR_IO || !m->up)
				client_stream_close(c);
		}
	}
	/* Detach the mailbox again when it feeds nothing from this client. */
	if (st != ELK_OK)
	{
		bool	feeds = false;

		for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
			feeds = feeds || m->subs[i].mb == mb;
		if (!feeds)
			mailbox_detach(mb, c);
	}
	return st;
}

elk_result_t
client_mqtt_unsubscribe(client_t* c, const char* filter, mailbox_t* mb)
{
	client_mqtt_t*	m;
	client_sub_t*	sub = NULL;
	bool		others = false;
	bool		feeds = false;

	if (!c ||
	    !mb ||
	    !filter)
		return ELK_ERR_INVALID;
	m = client_mqtt_state(c);
	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		if (m->subs[i].mb == mb &&
		    strcmp(m->subs[i].filter, filter) == 0)
			sub = &m->subs[i];
	}
	if (!sub)
	{
		client_set_error(c, "the client is not subscribed to '%s' for this mailbox", filter);
		return ELK_ERR_INVALID;
	}
	sub->mb = NULL;
	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		others = others || (m->subs[i].mb && strcmp(m->subs[i].filter, filter) == 0);
		feeds  = feeds || m->subs[i].mb == mb;
	}
	if (!feeds)
		mailbox_detach(mb, c);
	if (!others &&
	    m->up)
	{
		u8	frame[PACKET_MAX];
		u32	n;

		m->packet_id = (u16)(m->packet_id + 1 ? m->packet_id + 1 : 1);
		n = mqtt_subscribe_frame(frame, sizeof(frame), m->packet_id, filter, true);
		if (exchange(c, os_now_ms() + client_timeout_ms(c), frame, n, on_ignored, NULL) != ELK_OK)
			client_stream_close(c);
	}
	return ELK_OK;
}

elk_result_t
client_mqtt_pump(client_t* c, u64 deadline_ms)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	u8		body[PACKET_MAX];
	u8		first = 0;
	u32		len = 0;
	elk_result_t	st;

	if (!m->up)
	{
		st = session_up(c, deadline_ms > os_now_ms() ? deadline_ms : os_now_ms() + client_timeout_ms(c));
		return st;	/* the retained messages of the subscriptions are in the mailboxes now */
	}
	st = next_packet(c, deadline_ms, &first, body, &len);
	if (st != ELK_OK)
		return st;
	dispatch(c, first, body, len);
	return ELK_OK;
}

void
client_mqtt_forget_mailbox(client_t* c, mailbox_t* mb)
{
	client_mqtt_t*	m = client_mqtt_state(c);
	bool		any = false;

	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		if (m->subs[i].mb == mb)
		{
			m->subs[i].mb = NULL;
			any = true;
		}
	}
	(void)any;
	mailbox_detach(mb, c);
}

void
client_mqtt_goodbye(client_t* c)
{
	static const u8	disconnect_packet[] = { MQTT_DISCONNECT, 0 };

	if (client_mqtt_state(c)->up)
		(void)client_stream_send(c, disconnect_packet, sizeof(disconnect_packet), os_now_ms() + 100);
}

void
client_mqtt_release(client_t* c)
{
	client_mqtt_t*	m = client_mqtt_state(c);

	for (u32 i = 0; i < CLIENT_SUBS_MAX; i++)
	{
		if (m->subs[i].mb)
			client_mqtt_forget_mailbox(c, m->subs[i].mb);
	}
}
