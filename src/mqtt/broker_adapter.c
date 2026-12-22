/**
 * @file
 * @brief The MQTT 3.1.1 broker adapter of the TCP stream medium; see broker_adapter.h.
 */
#define _GNU_SOURCE
#include "mqtt/broker_adapter.h"
#include "device/action.h"
#include "device/encode.h"
#include "device/fault.h"
#include "device/machine.h"
#include "mqtt/mqtt_payload.h"
#include "os/os_time.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

/* One bit per published point, 32 to a word. */
static inline bool
bit_test(const u32* set, u32 i)
{
	return (set[i / 32] >> (i % 32)) & 1;
}

static inline void
bit_set(u32* set, u32 i)
{
	set[i / 32] |= 1u << (i % 32);
}

static inline void
bit_clear(u32* set, u32 i)
{
	set[i / 32] &= ~(1u << (i % 32));
}

/* Whether the session is still owed retained messages (those of a SUBSCRIBE it made). */
static bool
retained_pending(const mqtt_session_t* s)
{
	if (s->stored_due ||
	    s->sys_retained)
		return true;
	for (u32 w = 0; w < MQTT_BROKER_BIT_WORDS; w++)
	{
		if (s->retained_due[w])
			return true;
	}
	return false;
}

/* The first set bit below @p count at or after @p from, going round to the start; @p count when none. */
static u32
bit_next(const u32* set, u32 count, u32 from)
{
	if (count == 0)
		return 0;
	if (from >= count)
		from = 0;
	for (u32 n = 0; n < count; n++)
	{
		u32	i = (from + n) % count;

		if (i % 32 == 0 &&
		    set[i / 32] == 0)
		{
			n += 31;	/* the whole word is clear (the loop adds the last one) */
			continue;
		}
		if (bit_test(set, i))
			return i;
	}
	return count;
}

static inline mqtt_session_t*
session_of(net_conn_t* conn)
{
	return conn->state;
}

/* Compares two secrets in time that depends on their lengths only. */
static bool
secret_eq(const char* a, u32 a_len, const u8* b, u32 b_len)
{
	u32	diff = a_len ^ b_len;

	for (u32 i = 0; i < b_len; i++)
		diff |= (u32)((u8)a[i < a_len ? i : 0] ^ b[i]);
	return diff == 0;
}

static u32
now_seconds(u64 now_ms)
{
	return (u32)(now_ms / 1000);
}

/* The connection breaks the protocol (or the limits): it is closed, and the packet counted as rejected. */
static void
violation(mqtt_broker_adapter_t* broker, net_conn_t* nc, const char* what)
{
	mqtt_session_t*	s = session_of(nc);

	LOG_WARN("mqtt client %s: %s, closing", nc->peer ? nc->peer : "?", what);
	net_obs_rejected(broker->options.obs);
	s->close_req    = true;
	s->close_reason = NET_CLOSE_ERROR;
}

/* Appends bytes to the queue, as one WebSocket frame of @p opcode on a connection that speaks it. */
static void
tx_put(mqtt_session_t* s, u8 opcode, const u8* data, u32 len)
{
	if (s->under == MQTT_UNDER_WEBSOCKET)
		s->tx_len += websocket_header_build(s->tx + s->tx_len, opcode, len);
	memcpy(s->tx + s->tx_len, data, len);
	s->tx_len += len;
}

/* Queues a built control packet behind the others, after the frame hook saw it; a client that leaves
 * too many unread is closed. A publish at the head of the queue does not count against the limit. */
static bool
queue(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8* frame, u32 cap, u32 len)
{
	mqtt_session_t*	s = session_of(nc);

	if (len == 0)
	{
		violation(broker, nc, "does not read its packets");
		return false;
	}
	len = net_frame_trace(broker->options.obs, NET_FRAME_SENT, nc->peer, frame, len, cap);
	if (len == 0)
		return true;	/* the hook dropped it */
	if (s->tx_len - s->publish_len + len + 4 > MQTT_BROKER_CTRL_MAX)
	{
		violation(broker, nc, "does not read its packets");
		return false;
	}
	tx_put(s, WEBSOCKET_BINARY, frame, len);
	broker->packets[1][frame[0] >> 4]++;
	return true;
}

/* Refuses a CONNECT: CONNACK with @p code, then the connection closes. */
static void
refuse(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 code)
{
	mqtt_session_t*	s = session_of(nc);
	u8		frame[5];
	u32		len;

	broker->refused++;
	LOG_INFO("mqtt client %s refused: %s", nc->peer ? nc->peer : "?", mqtt_connack_text(code));
	len = mqtt_connack_frame(frame, sizeof(frame), false, code);
	if (s->v5)
	{
		static const u8	reasons[] = { 0, MQTT5_UNSPECIFIED, MQTT5_BAD_CLIENT_ID, MQTT5_UNSPECIFIED, MQTT5_BAD_LOGIN };

		frame[1] = 3;
		frame[3] = code < sizeof(reasons) ? reasons[code] : code;	/* a reason code passes as it is */
		frame[4] = 0;	/* no properties */
		len      = 5;
	}
	if (queue(broker, nc, frame, sizeof(frame), len))
		s->close_after_tx = true;
}

static void	point_path(const mqtt_broker_adapter_t* broker, u32 i, char out[DEVICE_MQTT_PATH_MAX]);
static void	resubscribe(const mqtt_broker_adapter_t* broker, mqtt_session_t* s);
static void	publish_will(mqtt_broker_adapter_t* broker, const u8* will, u32 len, u8 qos, const char* from);
static u8	granted_by(const char (*filters)[MQTT_TOPIC_MAX + 1], const u8* qos, u32 count, const char* topic);

/* The kept session of @p client_id; NULL when there is none. */
static mqtt_kept_t*
kept_find(mqtt_broker_adapter_t* broker, const char* client_id)
{
	for (u32 i = 0; broker->kept && i < MQTT_BROKER_KEPT; i++)
	{
		if (broker->kept[i].used &&
		    strcmp(broker->kept[i].client_id, client_id) == 0)
			return &broker->kept[i];
	}
	return NULL;
}

/* The points the QoS 1 and 2 filters of a kept session match. */
static void
kept_watch(const mqtt_broker_adapter_t* broker, mqtt_kept_t* k)
{
	char	path[DEVICE_MQTT_PATH_MAX];

	memset(k->watched, 0, sizeof(k->watched));
	for (u32 i = 0; i < broker->point_count; i++)
	{
		point_path(broker, i, path);
		if (granted_by(k->filters, k->filter_qos, k->filter_count, path) > 0)
			bit_set(k->watched, i);
	}
}

/* Publishes the delayed wills that are due and forgets the sessions that expired. */
static void
kept_expire(mqtt_broker_adapter_t* broker, u64 now_ms)
{
	for (u32 i = 0; broker->kept && i < MQTT_BROKER_KEPT; i++)
	{
		mqtt_kept_t*	k = &broker->kept[i];
		bool		over = k->expires_ms != 0 && k->expires_ms <= now_ms;

		if (!k->used)
			continue;
		if (k->will_len > 0 &&
		    (over || k->will_due_ms <= now_ms))
		{
			u32	len = k->will_len;

			k->will_len = 0;
			publish_will(broker, k->will, len, k->will_qos, k->client_id);
		}
		if (over)
			k->used = false;
	}
}

/* Ends a kept session: its will, if one still waits, is published now. */
static void
kept_drop(mqtt_broker_adapter_t* broker, mqtt_kept_t* k)
{
	u32	len = k->will_len;

	k->used     = false;
	k->will_len = 0;
	if (len > 0)
		publish_will(broker, k->will, len, k->will_qos, k->client_id);
}

/* Keeps what of a session outlives its connection, in the place of an older one of its id, a free one or
 * the oldest one. */
static void
keep_session(mqtt_broker_adapter_t* broker, mqtt_session_t* s)
{
	mqtt_kept_t*	k = kept_find(broker, s->client_id);
	u32		off = 0;

	for (u32 i = 0; !k && i < MQTT_BROKER_KEPT; i++)
	{
		if (!broker->kept[i].used)
			k = &broker->kept[i];
	}
	if (!k)
	{
		k = &broker->kept[0];
		for (u32 i = 1; i < MQTT_BROKER_KEPT; i++)
		{
			if (broker->kept[i].order < k->order)
				k = &broker->kept[i];
		}
		LOG_INFO("mqtt client id '%s': the oldest kept session, forgotten for '%s'", k->client_id, s->client_id);
		kept_drop(broker, k);
	}
	memset(k, 0, sizeof(*k));
	k->used  = true;
	k->order = ++broker->kept_order;
	k->expires_ms = s->expiry_s == UINT32_MAX ? 0 : os_now_ms() + (u64)s->expiry_s * 1000;
	if (s->will_len > 0 &&
	    s->will_delay_s > 0)
	{
		k->will_len    = s->will_len;
		k->will_qos    = s->will_qos;
		k->will_due_ms = os_now_ms() + (u64)s->will_delay_s * 1000;
		memcpy(k->will, s->will, s->will_len);
		s->will_len = 0;
	}
	memcpy(k->filter_opts, s->filter_opts, sizeof(k->filter_opts));
	memcpy(k->client_id, s->client_id, sizeof(k->client_id));
	k->filter_count = s->filter_count;
	memcpy(k->filters, s->filters, sizeof(k->filters));
	memcpy(k->filter_qos, s->filter_qos, sizeof(k->filter_qos));
	k->qos2_count = s->qos2_count;
	memcpy(k->qos2_ids, s->qos2_ids, sizeof(k->qos2_ids));
	k->last_id        = s->last_id;
	k->inflight_count = s->inflight_count;
	memcpy(k->inflight, s->inflight, sizeof(k->inflight));
	k->unacked_len = s->unacked_len;
	memcpy(k->unacked, s->unacked, s->unacked_len);
	while (off < s->relay_len)
	{
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;

		if (mqtt_packet_split(s->relay + off, s->relay_len - off, &first, &body, &body_len, &used) != 1)
			break;
		if (first & 0x06)
		{
			memcpy(k->relay + k->relay_len, s->relay + off, used);
			k->relay_len += used;
		}
		off += used;
	}
	kept_watch(broker, k);
	for (u32 w = 0; w < MQTT_BROKER_BIT_WORDS; w++)
		k->live_due[w] = (s->live_due[w] | s->retained_due[w]) & k->watched[w];
}

/* Gives a new connection the session kept for its client id, and frees the place. */
static void
resume_session(mqtt_broker_adapter_t* broker, mqtt_session_t* s, mqtt_kept_t* k, u64 now_ms)
{
	s->filter_count = k->filter_count;
	memcpy(s->filters, k->filters, sizeof(s->filters));
	memcpy(s->filter_opts, k->filter_opts, sizeof(s->filter_opts));
	memcpy(s->filter_qos, k->filter_qos, sizeof(s->filter_qos));
	s->qos2_count = k->qos2_count;
	memcpy(s->qos2_ids, k->qos2_ids, sizeof(s->qos2_ids));
	s->last_id        = k->last_id;
	s->inflight_count = k->inflight_count;
	memcpy(s->inflight, k->inflight, sizeof(s->inflight));
	for (u32 i = 0; i < s->inflight_count; i++)
		s->inflight[i].expires_ms = now_ms + (u64)MQTT_BROKER_ACK_S * 1000;
	s->unacked_len = k->unacked_len;
	s->resend_end  = k->unacked_len;
	memcpy(s->unacked, k->unacked, k->unacked_len);
	s->relay_len = k->relay_len;
	memcpy(s->relay, k->relay, k->relay_len);
	resubscribe(broker, s);
	for (u32 w = 0; w < MQTT_BROKER_BIT_WORDS; w++)
		s->live_due[w] = k->live_due[w] & s->subscribed[w];
	k->used = false;
}

/* The CONNACK of an accepted CONNECT; for MQTT 5 it names the broker's limits. */
static bool
send_connack(mqtt_broker_adapter_t* broker, net_conn_t* nc, bool present, bool assigned)
{
	mqtt_session_t*	s = session_of(nc);
	u8		frame[32 + MQTT_ID_MAX];
	u8		props[24 + MQTT_ID_MAX];
	u32		n = 0;
	u32		len = 0;

	if (!s->v5)
		return queue(broker, nc, frame, sizeof(frame), mqtt_connack_frame(frame, sizeof(frame), present, 0));
	props[n++] = MQTT5_RECEIVE_MAXIMUM;
	props[n++] = 0;
	props[n++] = MQTT_BROKER_QOS2;
	props[n++] = MQTT5_MAXIMUM_PACKET_SIZE;
	props[n++] = 0;
	props[n++] = 0;
	props[n++] = (u8)(MQTT_BROKER_RX_MAX >> 8);
	props[n++] = (u8)MQTT_BROKER_RX_MAX;
	props[n++] = MQTT5_SUBSCRIPTION_IDS_AVAILABLE;
	props[n++] = 0;
	props[n++] = MQTT5_SHARED_AVAILABLE;
	props[n++] = 0;
	if (!broker->kept)
	{
		props[n++] = MQTT5_SESSION_EXPIRY;	/* nothing is kept, whatever was asked */
		memset(props + n, 0, 4);
		n += 4;
	}
	if (assigned)
	{
		props[n++] = MQTT5_ASSIGNED_CLIENT_ID;
		mqtt_string(props, &n, s->client_id, (u32)strlen(s->client_id));
	}
	frame[len++] = MQTT_CONNACK;
	frame[len++] = (u8)(3 + n);	/* below 128 */
	frame[len++] = present ? 1 : 0;
	frame[len++] = MQTT5_SUCCESS;
	frame[len++] = (u8)n;
	memcpy(frame + len, props, n);
	return queue(broker, nc, frame, sizeof(frame), len + n);
}

/* A client id lives once: the older sessions of the same id are closed (3.1.1, 3.1.4). */
static void
take_over(mqtt_broker_adapter_t* broker, const mqtt_session_t* s)
{
	for (u32 i = 0; i < broker->session_count; i++)
	{
		mqtt_session_t*	other = &broker->sessions[i];
		u8		frame[4] = { MQTT_DISCONNECT, 1, MQTT5_SESSION_TAKEN_OVER };

		if (other == s ||
		    !other->up ||
		    other->close_req ||
		    other->close_after_tx ||
		    strcmp(other->client_id, s->client_id) != 0)
			continue;
		LOG_INFO("mqtt client id '%s' connected again, closing the older session", s->client_id);
		if (other->persistent)
		{
			keep_session(broker, other);
			other->persistent = false;
		}
		other->close_reason = NET_CLOSE_PEER;
		broker->takeovers++;
		if (other->v5)
		{
			/* MQTT 5 says why before it closes. */
			tx_put(other, WEBSOCKET_BINARY, frame, 3);
			broker->packets[1][MQTT_DISCONNECT >> 4]++;
			other->close_after_tx = true;
		}
		else
			other->close_req = true;
	}
}

/* The will of a CONNECT as a message, with the properties a broker passes on. */
static void
take_will(mqtt_session_t* s, const mqtt_connect_t* c, u64 now_ms)
{
	char	topic[MQTT_TOPIC_MAX + 1];
	u8	props[MQTT_BROKER_RX_MAX];
	u32	n = mqtt5_forwarded(c->will_props, c->will_props_len, now_seconds(now_ms), props);

	memcpy(topic, c->will_topic, c->will_topic_len);
	topic[c->will_topic_len] = '\0';
	s->will_qos     = c->will_qos;
	s->will_delay_s = mqtt5_property_number(c->will_props, c->will_props_len, MQTT5_WILL_DELAY, 0);
	s->will_len     = mqtt5_message(s->will, sizeof(s->will), topic, props, n, c->will_message, c->will_message_len,
				       c->will_retain);
	/* An expiry interval runs from the publication, not from here. */
	{
		mqtt5_property_t	expiry;
		mqtt_publish_t		p;
		const u8*		kept = NULL;
		u32			kept_len = 0;

		if (s->will_len > 0 &&
		    mqtt5_message_parse(s->will, s->will_len, &p, &kept, &kept_len) &&
		    mqtt5_property_find(kept, kept_len, MQTT5_MESSAGE_EXPIRY, &expiry))
		{
			u8*	at = s->will + (kept - s->will) + expiry.start + 1;
			u32	interval = mqtt5_property_number(c->will_props, c->will_props_len, MQTT5_MESSAGE_EXPIRY, 0);

			at[0] = (u8)(interval >> 24);
			at[1] = (u8)(interval >> 16);
			at[2] = (u8)(interval >> 8);
			at[3] = (u8)interval;
		}
	}
}

static void
handle_connect(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	mqtt_connect_t	c;
	mqtt_kept_t*	kept;
	bool		assigned;

	if (!mqtt_parse_connect(first, body, len, &c))
	{
		violation(broker, nc, "sent a malformed CONNECT");
		return;
	}
	if (c.level != 4 &&
	    c.level != 5)
	{
		refuse(broker, nc, 1);
		return;
	}
	s->v5 = c.level == 5;
	if (s->v5 &&
	    (!mqtt5_properties_ok(c.props, c.props_len, MQTT5_IN_CONNECT) ||
	     !mqtt5_properties_ok(c.will_props, c.will_props_len, MQTT5_IN_WILL)))
	{
		violation(broker, nc, "sent malformed CONNECT properties");
		return;
	}
	if (s->v5)
	{
		mqtt5_property_t	method;

		if (mqtt5_property_find(c.props, c.props_len, MQTT5_AUTH_METHOD, &method))
		{
			refuse(broker, nc, MQTT5_BAD_AUTH_METHOD);
			return;
		}
	}
	if (c.client_id_len > MQTT_ID_MAX ||
	    (!s->v5 && !c.clean_session &&
	     (c.client_id_len == 0 || !broker->kept)))
	{
		refuse(broker, nc, 2);
		return;
	}
	if (broker->username[0] != '\0' &&
	    (!c.has_username ||
	     !secret_eq(broker->username, (u32)strlen(broker->username), c.username, c.username_len) ||
	     !secret_eq(broker->password, (u32)strlen(broker->password),
			c.has_password ? c.password : (const u8*)"", c.has_password ? c.password_len : 0)))
	{
		refuse(broker, nc, 4);
		return;
	}
	assigned = c.client_id_len == 0;
	if (assigned)
		snprintf(s->client_id, sizeof(s->client_id), "elk-%u", ++broker->anonymous_ids);
	else
	{
		memcpy(s->client_id, c.client_id, c.client_id_len);
		s->client_id[c.client_id_len] = '\0';
	}
	s->expiry_s = s->v5 ? mqtt5_property_number(c.props, c.props_len, MQTT5_SESSION_EXPIRY, 0)
			    : c.clean_session ? 0 : UINT32_MAX;
	if (!broker->kept)
		s->expiry_s = 0;
	s->persistent  = s->expiry_s > 0;
	s->max_packet  = mqtt5_property_number(c.props, c.props_len, MQTT5_MAXIMUM_PACKET_SIZE, 0);
	s->receive_max = (u16)MIN(mqtt5_property_number(c.props, c.props_len, MQTT5_RECEIVE_MAXIMUM, MQTT_BROKER_INFLIGHT),
				  (u32)MQTT_BROKER_INFLIGHT);
	take_over(broker, s);
	kept_expire(broker, now_ms);
	kept = kept_find(broker, s->client_id);
	if (kept &&
	    c.clean_session)
	{
		kept_drop(broker, kept);
		kept = NULL;
	}
	if (!send_connack(broker, nc, kept != NULL, assigned))
		return;
	if (kept)
	{
		u8	frame[4];

		resume_session(broker, s, kept, now_ms);
		/* What was received but not completed is asked for again; the publishes follow (DUP). */
		for (u32 i = 0; i < s->inflight_count; i++)
		{
			if (s->inflight[i].await == MQTT_PUBCOMP)
				(void)queue(broker, nc, frame, sizeof(frame),
					    mqtt_puback_frame(frame, sizeof(frame), MQTT_PUBREL, s->inflight[i].id));
		}
	}
	if (c.has_will)
		take_will(s, &c, now_ms);
	s->up          = true;
	s->keepalive_ms = (u64)c.keepalive_s * 1500;
	s->last_rx_ms  = now_ms;
	broker->connects++;
	LOG_DEBUG("mqtt client %s connected as '%s' (MQTT %s, keep-alive %us)", nc->peer ? nc->peer : "?", s->client_id,
		  s->v5 ? "5" : "3.1.1", c.keepalive_s);
}

/* The topic of published point @p i: device_mqtt_path() of its device's prefix and its own topic. */
static void
point_path(const mqtt_broker_adapter_t* broker, u32 i, char out[DEVICE_MQTT_PATH_MAX])
{
	const point_t*	point = &broker->points[i].dev->points[broker->points[i].index];

	device_mqtt_path(broker->points[i].dev->mqtt_prefix, point->mqtt_topic, out);
}

/* The broker's status topics; the value of each is built by sys_value(). */
static const char* const SYS_TOPICS[MQTT_BROKER_SYS_COUNT] = {
	"$SYS/broker/version",
	"$SYS/broker/uptime",
	"$SYS/broker/clients/connected",
	"$SYS/broker/messages/received",
	"$SYS/broker/messages/sent",
	"$SYS/broker/publish/messages/received",
	"$SYS/broker/publish/messages/sent",
};

/* The text of status topic @p i as of @p now_ms. */
static void
sys_value(const mqtt_broker_adapter_t* broker, u32 i, u64 now_ms, char* out, u32 cap)
{
	u64	total = 0;
	u32	n = 0;

	switch (i)
	{
	case 0: { snprintf(out, cap, "elk %d.%d.%d", ELK_VERSION_MAJOR, ELK_VERSION_MINOR, ELK_VERSION_PATCH); } break;
	case 1: { snprintf(out, cap, "%llu seconds", (unsigned long long)((now_ms - broker->started_ms) / 1000)); } break;
	case 2:
	{
		for (u32 k = 0; k < broker->session_count; k++)
			n += broker->sessions[k].up ? 1 : 0;
		snprintf(out, cap, "%u", n);
	} break;
	case 3:
	case 4:
	{
		for (u32 t = 0; t < 16; t++)
			total += broker->packets[i - 3][t];
		snprintf(out, cap, "%llu", (unsigned long long)total);
	} break;
	case 5: { snprintf(out, cap, "%llu", (unsigned long long)broker->publishes_in); } break;
	case 6: { snprintf(out, cap, "%llu", (unsigned long long)broker->publishes_out); } break;
	default: { INVALID_CODE_PATH; } break;
	}
}

/* The topic of the retained message in @p slot, NUL-terminated; false when the slot is free. */
static bool
stored_topic(const mqtt_retained_t* slot, char out[MQTT_TOPIC_MAX + 1])
{
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u8		first = 0;
	mqtt_publish_t	p;

	if (slot->len == 0 ||
	    mqtt_packet_split(slot->frame, slot->len, &first, &body, &body_len, &used) != 1 ||
	    !mqtt_parse_publish(first, body, body_len, &p))
		return false;
	memcpy(out, p.topic, p.topic_len);
	out[p.topic_len] = '\0';
	return true;
}

/* Whether any filter of the session matches @p topic. */
static bool
session_wants(const mqtt_session_t* s, const char* topic)
{
	for (u32 f = 0; f < s->filter_count; f++)
	{
		if (mqtt_topic_match(s->filters[f], topic))
			return true;
	}
	return false;
}

/* The highest QoS of the filters that match @p topic. */
static u8
granted_by(const char (*filters)[MQTT_TOPIC_MAX + 1], const u8* qos, u32 count, const char* topic)
{
	u8	best = 0;

	for (u32 f = 0; f < count; f++)
	{
		if (qos[f] > best &&
		    mqtt_topic_match(filters[f], topic))
			best = qos[f];
	}
	return best;
}

/* Whether a subscription takes a message of the client @p from, and with which QoS and retain flag: every
 * matching filter counts, but one with No Local for the client's own message. */
static bool
route(const char (*filters)[MQTT_TOPIC_MAX + 1], const u8* qos, const u8* opts, u32 count, const char* topic,
      const char* from, const char* to, u8* best, bool* as_published)
{
	bool	own = from && strcmp(from, to) == 0;
	bool	found = false;

	*best         = 0;
	*as_published = false;
	for (u32 f = 0; f < count; f++)
	{
		if (!mqtt_topic_match(filters[f], topic) ||
		    (own && (opts[f] & MQTT5_NO_LOCAL)))
			continue;
		found          = true;
		*best          = MAX(*best, qos[f]);
		*as_published |= (opts[f] & MQTT5_RETAIN_AS_PUBLISHED) != 0;
	}
	return found;
}

/* The QoS a publish at @p topic may have for this session. */
static u8
granted(const mqtt_session_t* s, const char* topic)
{
	return granted_by(s->filters, s->filter_qos, s->filter_count, topic);
}

/* Whether no further publish of QoS 1 or 2 may be built: the window is full, or a session that is kept
 * has no room to hold another one for a resend. */
static bool
window_full(const mqtt_session_t* s)
{
	return s->inflight_count >= s->receive_max ||
	       (s->persistent && sizeof(s->unacked) - s->unacked_len < MQTT_BROKER_MESSAGE_MAX);
}

/* Whether the handling of further packets waits for the retained messages of a SUBSCRIBE to be queued. Not
 * while the window is full: only an acknowledgement, which may lie behind other packets, would free it. */
static bool
holds_input(const mqtt_session_t* s)
{
	return !window_full(s) &&
	       retained_pending(s);
}

/* Recomputes the points a session's filters match, and forgets what it is no longer owed. */
static void
resubscribe(const mqtt_broker_adapter_t* broker, mqtt_session_t* s)
{
	char	path[DEVICE_MQTT_PATH_MAX];

	memset(s->subscribed, 0, sizeof(s->subscribed));
	for (u32 i = 0; i < broker->point_count; i++)
	{
		point_path(broker, i, path);
		for (u32 f = 0; f < s->filter_count; f++)
		{
			if (!mqtt_topic_match(s->filters[f], path))
				continue;
			bit_set(s->subscribed, i);
			break;
		}
	}
	for (u32 i = 0; i < MQTT_BROKER_SYS_COUNT; i++)
	{
		if (!session_wants(s, SYS_TOPICS[i]))
		{
			s->sys_retained &= ~(1u << i);
			s->sys_live     &= ~(1u << i);
		}
	}
	for (u32 i = 0; broker->stored && i < MQTT_BROKER_RETAINED; i++)
	{
		char	topic[MQTT_TOPIC_MAX + 1];

		if (stored_topic(&broker->stored[i], topic) &&
		    !session_wants(s, topic))
			s->stored_due &= ~(1u << i);
	}
	for (u32 w = 0; w < MQTT_BROKER_BIT_WORDS; w++)
	{
		s->retained_due[w] &= s->subscribed[w];
		s->live_due[w]     &= s->subscribed[w];
	}
}

/* A granted filter owes the current value of every point it matches, as retained. */
static void
owe_retained(const mqtt_broker_adapter_t* broker, mqtt_session_t* s, const char* filter)
{
	char	path[DEVICE_MQTT_PATH_MAX];

	for (u32 i = 0; i < broker->point_count; i++)
	{
		point_path(broker, i, path);
		if (mqtt_topic_match(filter, path))
			bit_set(s->retained_due, i);
	}
	for (u32 i = 0; broker->stored && i < MQTT_BROKER_RETAINED; i++)
	{
		char	topic[MQTT_TOPIC_MAX + 1];

		if (stored_topic(&broker->stored[i], topic) &&
		    mqtt_topic_match(filter, topic))
			s->stored_due |= 1u << i;
	}
	for (u32 i = 0; i < MQTT_BROKER_SYS_COUNT; i++)
	{
		if (mqtt_topic_match(filter, SYS_TOPICS[i]))
			s->sys_retained |= 1u << i;
	}
}

static void
handle_subscribe(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len)
{
	mqtt_session_t*	s = session_of(nc);
	mqtt_subscribe_t sub;
	mqtt_filter_t	f;
	u32		offset = 0;
	u8		codes[MQTT_BROKER_SUBSCRIBE_MAX];
	u8		frame[5 + MQTT_BROKER_SUBSCRIBE_MAX];
	u32		n = 0;
	u32		size;

	if (!(s->v5 ? mqtt5_parse_subscribe(first, body, len, &sub) : mqtt_parse_subscribe(first, body, len, &sub)) ||
	    sub.unsubscribe)
	{
		violation(broker, nc, "sent a malformed SUBSCRIBE");
		return;
	}
	if (sub.count > MQTT_BROKER_SUBSCRIBE_MAX)
	{
		violation(broker, nc, "subscribes to too many filters at once");
		return;
	}
	while (mqtt_filter_next(&sub, &offset, &f))
	{
		u32	at = MQTT_BROKER_FILTERS;
		u8	options = f.qos;	/* MQTT 3.1.1: the QoS and nothing else */
		bool	fresh = false;

		codes[n++] = MQTT5_UNSPECIFIED;
		if (s->v5 &&
		    f.filter_len >= 7 &&
		    memcmp(f.filter, "$share/", 7) == 0)
		{
			codes[n - 1] = MQTT5_NO_SHARED;
			continue;
		}
		if (!mqtt_filter_ok((const char*)f.filter, f.filter_len))
		{
			if (s->v5)
				codes[n - 1] = MQTT5_BAD_TOPIC_FILTER;
			continue;
		}
		for (u32 i = 0; i < s->filter_count; i++)
		{
			if (strlen(s->filters[i]) == f.filter_len &&
			    memcmp(s->filters[i], f.filter, f.filter_len) == 0)
				at = i;
		}
		if (at == MQTT_BROKER_FILTERS &&
		    s->filter_count < MQTT_BROKER_FILTERS)
		{
			fresh = true;
			at = s->filter_count++;
			memcpy(s->filters[at], f.filter, f.filter_len);
			s->filters[at][f.filter_len] = '\0';
		}
		if (at == MQTT_BROKER_FILTERS)
		{
			if (s->v5)
				codes[n - 1] = MQTT5_QUOTA_EXCEEDED;
			continue;
		}
		s->filter_qos[at]  = options & 0x03;
		s->filter_opts[at] = options;
		codes[n - 1]       = options & 0x03;
		resubscribe(broker, s);
		if ((options & MQTT5_RETAIN_HANDLING) == 0 ||
		    ((options & MQTT5_RETAIN_HANDLING) == 0x10 && fresh))
			owe_retained(broker, s, s->filters[at]);
	}
	if (!s->v5)
		size = mqtt_suback_frame(frame, sizeof(frame), sub.packet_id, codes, n);
	else
	{
		frame[0] = MQTT_SUBACK;
		frame[1] = (u8)(3 + n);
		frame[2] = (u8)(sub.packet_id >> 8);
		frame[3] = (u8)sub.packet_id;
		frame[4] = 0;	/* no properties */
		memcpy(frame + 5, codes, n);
		size = 5 + n;
	}
	(void)queue(broker, nc, frame, sizeof(frame), size);
}

static void
handle_unsubscribe(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len)
{
	mqtt_session_t*	s = session_of(nc);
	mqtt_subscribe_t sub;
	mqtt_filter_t	f;
	u32		offset = 0;
	u8		frame[5 + MQTT_BROKER_SUBSCRIBE_MAX];
	u32		n = 0;
	u32		size;

	if (!(s->v5 ? mqtt5_parse_subscribe(first, body, len, &sub) : mqtt_parse_subscribe(first, body, len, &sub)) ||
	    !sub.unsubscribe ||
	    (s->v5 && sub.count > MQTT_BROKER_SUBSCRIBE_MAX))
	{
		violation(broker, nc, "sent a malformed UNSUBSCRIBE");
		return;
	}
	while (mqtt_filter_next(&sub, &offset, &f))
	{
		u8	code = MQTT5_NO_SUBSCRIPTION;

		for (u32 i = 0; i < s->filter_count; i++)
		{
			u32	last = s->filter_count - 1;

			if (strlen(s->filters[i]) != f.filter_len ||
			    memcmp(s->filters[i], f.filter, f.filter_len) != 0)
				continue;
			memmove(s->filters[i], s->filters[last], sizeof(s->filters[i]));
			s->filter_qos[i]  = s->filter_qos[last];
			s->filter_opts[i] = s->filter_opts[last];
			s->filter_count--;
			code = MQTT5_SUCCESS;
			break;
		}
		if (s->v5)
			frame[5 + n++] = code;
	}
	resubscribe(broker, s);
	if (!s->v5)
		size = mqtt_unsuback_frame(frame, sizeof(frame), sub.packet_id);
	else
	{
		frame[0] = MQTT_UNSUBACK;
		frame[1] = (u8)(3 + n);
		frame[2] = (u8)(sub.packet_id >> 8);
		frame[3] = (u8)sub.packet_id;
		frame[4] = 0;
		size = 5 + n;
	}
	(void)queue(broker, nc, frame, sizeof(frame), size);
}

/* Queues the acknowledgement of a write (or holds it back for a delay fault) after the device faults of
 * its point were decided: `error` and `drop` suppress it, `corrupt` flips its last byte. */
static void
acknowledge(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 type, u16 packet_id, u8 reason,
	    const fault_decision_t* decision, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	u8		frame[5];
	u32		len = mqtt_puback_frame(frame, sizeof(frame), type, packet_id);

	if (len == 0)
		return;
	if (reason != MQTT5_SUCCESS)
	{
		frame[1] = 3;
		frame[4] = reason;
		len      = 5;
	}
	if (decision->exception_code != 0 ||
	    decision->drop)
	{
		broker->acks_dropped++;
		return;
	}
	if (decision->corrupt != FAULT_CORRUPT_NONE)
		frame[3] ^= 0xFF;
	if (decision->delay_ms == 0)
	{
		(void)queue(broker, nc, frame, sizeof(frame), len);
		return;
	}
	if (s->ack_count == MQTT_BROKER_ACKS)
	{
		broker->acks_dropped++;
		return;
	}
	memcpy(s->acks[s->ack_count].frame, frame, sizeof(frame));
	s->acks[s->ack_count].len = (u8)len;
	s->acks[s->ack_count].due_ms = now_ms + decision->delay_ms;
	s->ack_count++;
}

/* Queues the held acknowledgements whose delay is over, in the order they were decided. */
static void
release_acks(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	u32	i = 0;

	while (i < s->ack_count)
	{
		u8	frame[5];
		u32	len = s->acks[i].len;

		if (s->acks[i].due_ms > now_ms)
		{
			i++;
			continue;
		}
		memcpy(frame, s->acks[i].frame, sizeof(frame));
		memmove(&s->acks[i], &s->acks[i + 1], (s->ack_count - i - 1) * sizeof(s->acks[0]));
		s->ack_count--;
		(void)queue(broker, nc, frame, sizeof(frame), len);
	}
}

/* Keeps the retained message of a topic that is no point; an empty one forgets the topic. */
static void
store(mqtt_broker_adapter_t* broker, const mqtt_publish_t* p, const u8* props, u32 props_len)
{
	char	topic[MQTT_TOPIC_MAX + 1];
	u32	free_slot = MQTT_BROKER_RETAINED;
	u32	slot = MQTT_BROKER_RETAINED;

	if (!broker->stored ||
	    p->topic_len == 0 ||
	    p->topic_len > MQTT_TOPIC_MAX ||
	    p->topic[0] == '$')
		return;
	for (u32 i = 0; i < MQTT_BROKER_RETAINED; i++)
	{
		if (!stored_topic(&broker->stored[i], topic) ||
		    mqtt5_message_expired(broker->stored[i].frame, broker->stored[i].len, now_seconds(os_now_ms())))
		{
			free_slot = MIN(free_slot, i);
			continue;
		}
		if (strlen(topic) == p->topic_len &&
		    memcmp(topic, p->topic, p->topic_len) == 0)
			slot = i;
	}
	if (p->payload_len == 0)
	{
		if (slot == MQTT_BROKER_RETAINED)
			return;
		broker->stored[slot].len = 0;
		for (u32 k = 0; k < broker->session_count; k++)
			broker->sessions[k].stored_due &= ~(1u << slot);
		return;
	}
	if (slot == MQTT_BROKER_RETAINED)
		slot = free_slot;
	if (slot == MQTT_BROKER_RETAINED)
	{
		broker->stored_dropped++;
		return;
	}
	memcpy(topic, p->topic, p->topic_len);
	topic[p->topic_len] = '\0';
	broker->stored[slot].qos = p->qos;
	broker->stored[slot].len = mqtt5_message(broker->stored[slot].frame, sizeof(broker->stored[slot].frame),
						 topic, props, props_len, p->payload, p->payload_len, true);
}

/* Queues a message of the client @p from (NULL: the broker's own) at a topic that is no point for every
 * session subscribed to it. */
static void
relay(mqtt_broker_adapter_t* broker, const mqtt_publish_t* p, const u8* props, u32 props_len, const char* from)
{
	char	topic[MQTT_TOPIC_MAX + 1];
	u8	frame[MQTT_BROKER_MESSAGE_MAX];
	u8	out[MQTT_BROKER_MESSAGE_MAX];
	u32	len;

	if (p->topic_len == 0 ||
	    p->topic_len > MQTT_TOPIC_MAX ||
	    p->topic[0] == '$')
		return;		/* `$` topics are the broker's own */
	memcpy(topic, p->topic, p->topic_len);
	topic[p->topic_len] = '\0';
	len = mqtt5_message(frame, sizeof(frame), topic, props, props_len, p->payload, p->payload_len, false);
	if (len == 0)
		return;
	for (u32 k = 0; k < broker->session_count; k++)
	{
		mqtt_session_t*	to = &broker->sessions[k];
		bool		as_published = false;
		u8		qos = 0;
		u32		n;

		if (!to->up ||
		    to->close_req ||
		    to->close_after_tx ||
		    !route(to->filters, to->filter_qos, to->filter_opts, to->filter_count, topic, from, to->client_id,
			   &qos, &as_published))
			continue;
		/* The packet id is given when the message is sent. */
		memcpy(out, frame, len);
		out[0] |= as_published && p->retain ? 1 : 0;
		n = mqtt_publish_set_qos(out, len, sizeof(out), MIN(p->qos, qos), 0);
		if (n == 0 ||
		    n > sizeof(to->relay) - to->relay_len)
		{
			broker->relay_dropped++;
			continue;
		}
		memcpy(to->relay + to->relay_len, out, n);
		to->relay_len += n;
		broker->relayed++;
	}
	/* A client that is away gets the QoS 1 and 2 messages when it is back. */
	for (u32 i = 0; broker->kept && i < MQTT_BROKER_KEPT; i++)
	{
		mqtt_kept_t*	to = &broker->kept[i];
		bool		as_published = false;
		u8		qos = 0;
		u32		n;

		if (!to->used ||
		    !route(to->filters, to->filter_qos, to->filter_opts, to->filter_count, topic, from, to->client_id,
			   &qos, &as_published) ||
		    MIN(p->qos, qos) == 0)
			continue;
		memcpy(out, frame, len);
		out[0] |= as_published && p->retain ? 1 : 0;
		n = mqtt_publish_set_qos(out, len, sizeof(out), MIN(p->qos, qos), 0);
		if (n == 0 ||
		    n > sizeof(to->relay) - to->relay_len)
		{
			broker->relay_dropped++;
			continue;
		}
		memcpy(to->relay + to->relay_len, out, n);
		to->relay_len += n;
		broker->relayed++;
	}
}

/* Publishes a function's reply at the call's Response Topic, with its Correlation Data, or at
 * `<topic>/response`; at the QoS of the call. */
static void
relay_answer(mqtt_broker_adapter_t* broker, const mqtt_publish_t* call, const u8* props, u32 props_len,
	     const u8* answer, u32 len)
{
	static const char	suffix[] = "/response";
	char			topic[MQTT_TOPIC_MAX + 1];
	mqtt_publish_t		p = { .payload = answer, .payload_len = len, .qos = call->qos };
	mqtt5_property_t	to;
	mqtt5_property_t	data = { 0 };
	const u8*		out_props = NULL;
	u32			out_len = 0;

	if (mqtt5_property_find(props, props_len, MQTT5_RESPONSE_TOPIC, &to))
	{
		p.topic     = to.data;
		p.topic_len = to.len;
	}
	else
	{
		if (call->topic_len + sizeof(suffix) - 1 > MQTT_TOPIC_MAX)
			return;
		memcpy(topic, call->topic, call->topic_len);
		memcpy(topic + call->topic_len, suffix, sizeof(suffix) - 1);
		p.topic     = (const u8*)topic;
		p.topic_len = (u32)(call->topic_len + sizeof(suffix) - 1);
	}
	if (mqtt5_property_find(props, props_len, MQTT5_CORRELATION_DATA, &data))
	{
		out_props = props + data.start;
		out_len   = data.size;
	}
	relay(broker, &p, out_props, out_len, NULL);
}

/* The reason an MQTT 5 client is given for what became of its publish. */
static u8
write_reason(mqtt_write_result_t result)
{
	switch (result)
	{
		case MQTT_WRITE_NOT_WRITABLE:
		case MQTT_WRITE_VETOED:		{ return MQTT5_NOT_AUTHORIZED; } break;
		case MQTT_WRITE_BAD_PAYLOAD:	{ return MQTT5_BAD_PAYLOAD_FORMAT; } break;
		case MQTT_WRITE_MACHINE:
		case MQTT_WRITE_OUT_OF_RANGE:	{ return MQTT5_IMPLEMENTATION_ERROR; } break;
		case MQTT_WRITE_OK:
		case MQTT_WRITE_UNKNOWN_TOPIC:
		case MQTT_WRITE_FUNCTION:
		case MQTT_WRITE_COUNT:
		default:			{ return MQTT5_SUCCESS; } break;
	}
}

static void
handle_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len, u64 now_ms)
{
	mqtt_session_t*		s = session_of(nc);
	mqtt_publish_t		p;
	fault_decision_t	decision = { 0 };
	device_t*		dev = NULL;
	mqtt_write_result_t	result;
	bool			repeat = false;
	u8			props[MQTT_BROKER_RX_MAX];
	u32			props_len = 0;
	u8			reason = MQTT5_SUCCESS;

	if (!mqtt_parse_publish(first, body, len, &p))
	{
		violation(broker, nc, "sent a malformed PUBLISH");
		return;
	}
	if (s->v5)
	{
		const u8*	block = NULL;
		u32		block_len = 0;
		u32		pos = 0;

		if (!mqtt5_block(p.payload, p.payload_len, &pos, &block, &block_len) ||
		    !mqtt5_properties_ok(block, block_len, MQTT5_IN_PUBLISH))
		{
			violation(broker, nc, "sent malformed PUBLISH properties");
			return;
		}
		p.payload     += pos;
		p.payload_len -= pos;
		props_len      = mqtt5_forwarded(block, block_len, now_seconds(now_ms), props);
	}
	if (p.qos == 2)
	{
		for (u32 i = 0; i < s->qos2_count; i++)
			repeat = repeat || s->qos2_ids[i] == p.packet_id;
		if (!repeat &&
		    s->qos2_count == MQTT_BROKER_QOS2)
		{
			violation(broker, nc, "has too many QoS 2 publishes in flight");
			return;
		}
	}
	broker->publishes_in++;
	if (repeat)
	{
		u8	frame[4];

		/* The client did not see our PUBREC: it is sent again, and the write is not repeated. */
		(void)queue(broker, nc, frame, sizeof(frame), mqtt_puback_frame(frame, sizeof(frame), MQTT_PUBREC, p.packet_id));
	}
	result = repeat ? MQTT_WRITE_OK : mqtt_write_point(broker->options.devices,
				  broker->options.device_count ? *broker->options.device_count : 0,
				  &broker->rng, (const char*)p.topic, p.topic_len, p.payload,
				  p.payload_len, now_ms, &dev, &decision);
	if (!repeat)
	{
		u8	answer[DEVICE_FUNCTION_REPLY_MAX];
		int	answer_len = -1;

		if (result == MQTT_WRITE_UNKNOWN_TOPIC &&
		    mqtt_call_function(broker->options.devices,
				       broker->options.device_count ? *broker->options.device_count : 0, &broker->rng,
				       (const char*)p.topic, p.topic_len, p.payload, p.payload_len, now_ms, &dev,
				       &decision, answer, sizeof(answer), &answer_len))
			result = MQTT_WRITE_FUNCTION;
		broker->writes[result]++;
		if (result == MQTT_WRITE_UNKNOWN_TOPIC ||
		    result == MQTT_WRITE_FUNCTION)
		{
			/* A call is not kept: a subscriber of later would see a request nobody makes. */
			if (p.retain &&
			    result == MQTT_WRITE_UNKNOWN_TOPIC)
				store(broker, &p, props, props_len);
			relay(broker, &p, props, props_len, s->client_id);
		}
		if (answer_len >= 0)
			relay_answer(broker, &p, props, props_len, answer, (u32)answer_len);
		if (s->v5)
			reason = write_reason(result);
		if (result != MQTT_WRITE_OK &&
		    result != MQTT_WRITE_FUNCTION)
			LOG_DEBUG("mqtt client %s: publish at %.*s not written (%s)", nc->peer ? nc->peer : "?",
				  (int)p.topic_len, (const char*)p.topic, mqtt_write_result_name(result));
	}
	if (p.qos == 2 &&
	    !repeat &&
	    reason < MQTT5_UNSPECIFIED)		/* a refusal ends the exchange: no PUBREL follows */
		s->qos2_ids[s->qos2_count++] = p.packet_id;
	if (p.qos > 0 &&
	    !repeat)
		acknowledge(broker, nc, p.qos == 1 ? MQTT_PUBACK : MQTT_PUBREC, p.packet_id, reason, &decision, now_ms);
	if (decision.restart &&
	    dev)
		device_restart(dev, now_ms);
}

static void
handle_pubrel(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len)
{
	mqtt_session_t*	s = session_of(nc);
	u16		id = 0;
	u8		frame[4];
	u8		reason = MQTT5_SUCCESS;

	if (!(s->v5 ? mqtt5_parse_ack(first, MQTT_PUBREL, body, len, &id, &reason)
		    : mqtt_parse_ack(first, MQTT_PUBREL, body, len, &id)))
	{
		violation(broker, nc, "sent a malformed PUBREL");
		return;
	}
	for (u32 i = 0; i < s->qos2_count; i++)
	{
		if (s->qos2_ids[i] != id)
			continue;
		s->qos2_ids[i] = s->qos2_ids[--s->qos2_count];
		break;
	}
	/* PUBCOMP answers every PUBREL, also one for an id this session does not hold (3.1.1, 4.3.3). */
	(void)queue(broker, nc, frame, sizeof(frame), mqtt_puback_frame(frame, sizeof(frame), MQTT_PUBCOMP, id));
}

/* Drops the publish of @p id from the ones held for a resend. */
static void
unacked_drop(mqtt_session_t* s, u16 id)
{
	u32	off = 0;

	while (off < s->unacked_len)
	{
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;
		mqtt_publish_t	p;

		if (mqtt_packet_split(s->unacked + off, s->unacked_len - off, &first, &body, &body_len, &used) != 1 ||
		    !mqtt_parse_publish(first, body, body_len, &p))
			return;
		if (p.packet_id != id)
		{
			off += used;
			continue;
		}
		memmove(s->unacked + off, s->unacked + off + used, s->unacked_len - off - used);
		s->unacked_len -= used;
		s->resend_off  -= off < s->resend_off ? used : 0;
		s->resend_end  -= off < s->resend_end ? used : 0;
		return;
	}
}

/* Gives the place of an acknowledged publish back. */
static void
inflight_remove(mqtt_session_t* s, u32 i)
{
	unacked_drop(s, s->inflight[i].id);
	s->inflight[i] = s->inflight[--s->inflight_count];
}

/* PUBACK, PUBREC or PUBCOMP of a publish to this client. One that answers nothing is ignored (its place may
 * have expired), unless no publish of this session could have been answered at all. */
static void
handle_ack(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 type, u8 first, const u8* body, u32 len, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	u16		id = 0;
	u8		frame[4];
	u32		i;
	u8		reason = MQTT5_SUCCESS;

	if (!(s->v5 ? mqtt5_parse_ack(first, type, body, len, &id, &reason) : mqtt_parse_ack(first, type, body, len, &id)))
	{
		violation(broker, nc, "sent a malformed acknowledgement");
		return;
	}
	if (s->last_id == 0)
	{
		violation(broker, nc, "acknowledges a publish it was never sent");
		return;
	}
	for (i = 0; i < s->inflight_count; i++)
	{
		if (s->inflight[i].id == id)
			break;
	}
	if (i < s->inflight_count &&
	    s->inflight[i].await == type)
	{
		if (type == MQTT_PUBREC &&
		    reason < MQTT5_UNSPECIFIED)
		{
			unacked_drop(s, id);	/* the message arrived: only the PUBREL is sent again */
			s->inflight[i].await      = MQTT_PUBCOMP;
			s->inflight[i].expires_ms = now_ms + (u64)MQTT_BROKER_ACK_S * 1000;
		}
		else
			inflight_remove(s, i);
	}
	if (type == MQTT_PUBREC &&
	    reason < MQTT5_UNSPECIFIED)		/* a PUBREC that refuses ends the exchange */
		(void)queue(broker, nc, frame, sizeof(frame), mqtt_puback_frame(frame, sizeof(frame), MQTT_PUBREL, id));
}

static void
handle_disconnect(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len)
{
	mqtt_session_t*	s = session_of(nc);
	const u8*	props = NULL;
	u32		props_len = 0;
	u32		pos = 1;
	u8		reason = len > 0 ? body[0] : MQTT5_SUCCESS;
	u32		expiry;

	if (first != MQTT_DISCONNECT ||
	    (len != 0 && !s->v5) ||
	    (len > 1 && (!mqtt5_block(body, len, &pos, &props, &props_len) ||
			 pos != len ||
			 !mqtt5_properties_ok(props, props_len, MQTT5_IN_DISCONNECT))))
	{
		violation(broker, nc, "sent a malformed DISCONNECT");
		return;
	}
	expiry = mqtt5_property_number(props, props_len, MQTT5_SESSION_EXPIRY, s->expiry_s);
	if (s->expiry_s == 0 &&
	    expiry > 0 &&
	    broker->kept)
	{
		violation(broker, nc, "gave an ending session a life in DISCONNECT");
		return;
	}
	s->expiry_s   = broker->kept ? expiry : 0;
	s->persistent = s->expiry_s > 0;
	if (reason == MQTT5_SUCCESS)
		s->will_len = 0;	/* a clean goodbye; any other reason keeps the will */
	s->close_req    = true;
	s->close_reason = NET_CLOSE_PEER;
}

/* Runs one packet of a session; the receive buffer still holds it. */
static void
handle_packet(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	u8		frame[4];

	net_obs_count_request(broker->options.obs, true, 0);
	if (!s->up)
	{
		if ((first & 0xF0) != MQTT_CONNECT)
		{
			violation(broker, nc, "sent a packet before CONNECT");
			return;
		}
		handle_connect(broker, nc, first, body, len, now_ms);
		return;
	}
	switch (first & 0xF0)
	{
		case MQTT_PUBLISH:
		{
			handle_publish(broker, nc, first, body, len, now_ms);
		} break;
		case MQTT_PUBACK:
		case MQTT_PUBREC:
		case MQTT_PUBCOMP:
		{
			handle_ack(broker, nc, first & 0xF0, first, body, len, now_ms);
		} break;
		case MQTT_PUBREL & 0xF0:
		{
			handle_pubrel(broker, nc, first, body, len);
		} break;
		case MQTT_SUBSCRIBE & 0xF0:
		{
			handle_subscribe(broker, nc, first, body, len);
		} break;
		case MQTT_UNSUBSCRIBE & 0xF0:
		{
			handle_unsubscribe(broker, nc, first, body, len);
		} break;
		case MQTT_PINGREQ:
		{
			if (first != MQTT_PINGREQ ||
			    len != 0)
				violation(broker, nc, "sent a malformed PINGREQ");
			else
				(void)queue(broker, nc, frame, sizeof(frame), mqtt_pingresp_frame(frame, sizeof(frame)));
		} break;
		case MQTT_DISCONNECT:
		{
			handle_disconnect(broker, nc, first, body, len);
		} break;
		default:
		{
			violation(broker, nc, "sent a packet a client may not send here");
		} break;
	}
}

/* Handles every whole packet in the receive buffer, then drops them from it. */
static void
process(mqtt_broker_adapter_t* broker, net_conn_t* nc, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	u32		done = 0;

	/* The retained messages a SUBSCRIBE is owed come before the answer to whatever the client sent after it
	 * (a client that sends SUBSCRIBE and PINGREQ together takes the PINGRESP for the end of them): the
	 * packets that follow wait in the receive buffer until they are queued (see broker_tick()). */
	while (!s->close_req &&
	       !s->close_after_tx)
	{
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;
		int		split = mqtt_packet_split(s->rx + done, s->rx_len - done, &first, &body, &body_len, &used);

		if (split < 0)
		{
			violation(broker, nc, "sent a malformed packet length");
			break;
		}
		if (split == 0)
			break;
		if (holds_input(s) &&
		    (first & 0xF0) != MQTT_PUBACK &&
		    (first & 0xF0) != MQTT_PUBREC &&
		    (first & 0xF0) != MQTT_PUBCOMP)
			break;
		/* The frame hook sees a copy and may rewrite it (or drop it); the connection stays framed by the original. */
		{
			u8	seen[MQTT_BROKER_RX_MAX];
			u32	seen_len = net_frame_rx(broker->options.obs, nc->peer, s->rx + done, used, seen, sizeof(seen));
			u32	seen_used = 0;

			if (seen_len > 0 &&
			    mqtt_packet_split(seen, seen_len, &first, &body, &body_len, &seen_used) == 1 &&
			    seen_used == seen_len)
			{
				broker->packets[0][first >> 4]++;
				handle_packet(broker, nc, first, body, body_len, now_ms);
			}
			else if (seen_len > 0)
				net_obs_rejected(broker->options.obs);
		}
		done += used;
	}
	memmove(s->rx, s->rx + done, s->rx_len - done);
	s->rx_len -= done;
	if (s->rx_len == sizeof(s->rx) &&
	    !s->close_req)
		violation(broker, nc, "sent a packet that does not fit the receive buffer");
}

/* --- net_proto_t adapter --- */

static void
broker_open(void* actx, net_conn_t* conn, u64 now_ms)
{
	const mqtt_broker_adapter_t*	broker = actx;

	memset(session_of(conn), 0, sizeof(mqtt_session_t));
	session_of(conn)->under = broker->options.websocket ? MQTT_UNDER_UNKNOWN : MQTT_UNDER_NOTHING;
	session_of(conn)->opened_ms   = now_ms;
	session_of(conn)->last_rx_ms  = now_ms;
}

/* Publishes the will of the client @p from, as a PUBLISH of the client would be. */
static void
publish_will(mqtt_broker_adapter_t* broker, const u8* will, u32 len, u8 qos, const char* from)
{
	mqtt_publish_t		p;
	mqtt5_property_t	expiry;
	fault_decision_t	decision = { 0 };
	device_t*		dev = NULL;
	u64			now_ms = os_now_ms();
	mqtt_write_result_t	result;
	const u8*		props = NULL;
	u32			props_len = 0;
	u8			block[MQTT_BROKER_MESSAGE_MAX];

	if (!mqtt5_message_parse(will, len, &p, &props, &props_len))
		return;
	p.qos = qos;
	/* The will holds its expiry as an interval: from now on it is a deadline like any other. */
	if (mqtt5_property_find(props, props_len, MQTT5_MESSAGE_EXPIRY, &expiry))
	{
		props_len = mqtt5_forwarded(props, props_len, now_seconds(now_ms), block);
		props     = block;
	}
	result = mqtt_write_point(broker->options.devices,
				  broker->options.device_count ? *broker->options.device_count : 0,
				  &broker->rng, (const char*)p.topic, p.topic_len, p.payload,
				  p.payload_len, now_ms, &dev, &decision);
	broker->writes[result]++;
	if (result == MQTT_WRITE_UNKNOWN_TOPIC)
	{
		if (p.retain)
			store(broker, &p, props, props_len);
		relay(broker, &p, props, props_len, from);
	}
	if (decision.restart &&
	    dev)
		device_restart(dev, now_ms);
}

static void
broker_close(void* actx, net_conn_t* conn)
{
	mqtt_broker_adapter_t*	broker = actx;
	mqtt_session_t*		s = session_of(conn);

	/* Kept first, so that it hears of its own will when it is back; keeping moves a delayed will along. */
	if (s->up &&
	    s->persistent &&
	    !broker->closing)
	{
		s->up = false;
		keep_session(broker, s);
	}
	if (s->will_len > 0 &&
	    !broker->closing)
	{
		s->up = false;		/* the session that ended gets nothing of it */
		publish_will(broker, s->will, s->will_len, s->will_qos, s->client_id);
	}
	memset(session_of(conn), 0, sizeof(mqtt_session_t));
}

static u32
broker_rx_room(void* actx, net_conn_t* conn)
{
	const mqtt_session_t*	s = session_of(conn);

	(void)actx;
	if (s->under == MQTT_UNDER_UPGRADE)
		return (u32)sizeof(s->relay) - s->upgrade_len;
	return (u32)sizeof(s->rx) - s->rx_len;	/* frames carry less than they take */
}

/* The end of a control frame: a ping is answered, a close ends the connection once it is answered. */
static void
ws_control(mqtt_broker_adapter_t* broker, net_conn_t* nc, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);

	if (s->ws_opcode == WEBSOCKET_PONG)
		return;
	if (s->ws_opcode == WEBSOCKET_CLOSE)
		process(broker, nc, now_ms);	/* what came before it, a DISCONNECT most likely */
	if (s->tx_len - s->publish_len + s->ws_control_len + 4 > MQTT_BROKER_CTRL_MAX)
	{
		violation(broker, nc, "does not read its packets");
		return;
	}
	if (s->ws_opcode == WEBSOCKET_PING)
		tx_put(s, WEBSOCKET_PONG, s->ws_control, s->ws_control_len);
	else
	{
		tx_put(s, WEBSOCKET_CLOSE, s->ws_control, MIN(s->ws_control_len, 2u));
		s->close_after_tx = true;
	}
}

/* Takes the frames of a WebSocket connection apart: the payload of the data frames is the MQTT stream. */
static void
ws_input(mqtt_broker_adapter_t* broker, net_conn_t* nc, const u8* data, u32 n, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);

	while (n > 0 &&
	       !s->close_req &&
	       !s->close_after_tx)
	{
		bool	control = (s->ws_opcode & 0x08) != 0;
		u32	take;

		if (!s->ws_in_frame)
		{
			websocket_frame_t	f;

			s->ws_head[s->ws_head_len++] = *data++;
			n--;
			if (websocket_header_parse(s->ws_head, s->ws_head_len, &f) == 0)
				continue;
			s->ws_head_len = 0;
			control        = (f.opcode & 0x08) != 0;
			if (!f.masked ||
			    f.reserved ||
			    (control && (!f.fin || f.len > WEBSOCKET_CONTROL_MAX)) ||
			    (f.opcode != WEBSOCKET_BINARY && f.opcode != WEBSOCKET_CONTINUATION &&
			     f.opcode != WEBSOCKET_CLOSE && f.opcode != WEBSOCKET_PING && f.opcode != WEBSOCKET_PONG))
			{
				violation(broker, nc, "sent a WebSocket frame MQTT does not use");
				return;
			}
			s->ws_in_frame    = true;
			s->ws_opcode      = f.opcode;
			s->ws_left        = f.len;
			s->ws_mask_at     = 0;
			s->ws_control_len = 0;
			memcpy(s->ws_mask, f.mask, sizeof(s->ws_mask));
		}
		take = (u32)MIN((u64)n, s->ws_left);
		if (!control)
			take = MIN(take, (u32)sizeof(s->rx) - s->rx_len);
		for (u32 i = 0; i < take; i++)
		{
			u8	byte = data[i] ^ s->ws_mask[s->ws_mask_at++ & 3];

			if (control)
				s->ws_control[s->ws_control_len++] = byte;
			else
				s->rx[s->rx_len++] = byte;
		}
		data       += take;
		n          -= take;
		s->ws_left -= take;
		if (s->ws_left == 0)
		{
			s->ws_in_frame = false;
			if (control)
				ws_control(broker, nc, now_ms);
		}
		else if (take == 0)
			break;		/* the receive buffer is full: process() says so */
	}
	process(broker, nc, now_ms);
}

/* Gathers the upgrade request and answers it; the frames that came behind it follow. */
static void
upgrade_input(mqtt_broker_adapter_t* broker, net_conn_t* nc, const u8* data, u32 n, u64 now_ms)
{
	static const char	refusal[] = "HTTP/1.1 400 Bad Request\r\nContent-Length: 0\r\nConnection: close\r\n\r\n";
	mqtt_session_t*		s = session_of(nc);
	char			answer[WEBSOCKET_RESPONSE_MAX];
	u32			take = MIN(n, (u32)sizeof(s->relay) - s->upgrade_len);
	u32			before = s->upgrade_len;
	u32			used = 0;
	int			len;

	memcpy(s->relay + s->upgrade_len, data, take);
	s->upgrade_len += take;
	len = websocket_upgrade(s->relay, s->upgrade_len, &used, answer, sizeof(answer));
	if (len == 0 &&
	    s->upgrade_len < sizeof(s->relay))
		return;
	if (len <= 0)
	{
		LOG_INFO("mqtt client %s: not a WebSocket upgrade, refused", nc->peer ? nc->peer : "?");
		tx_put(s, 0, (const u8*)refusal, (u32)sizeof(refusal) - 1);
		s->http_len       = s->tx_len;
		s->close_after_tx = true;
		return;
	}
	tx_put(s, 0, (const u8*)answer, (u32)len);	/* before the connection is a WebSocket: not framed */
	s->http_len    = s->tx_len;
	s->under       = MQTT_UNDER_WEBSOCKET;
	s->upgrade_len = 0;
	ws_input(broker, nc, data + (used - before), n - (used - before), now_ms);
}

static void
broker_feed(void* actx, net_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	mqtt_session_t*	s = session_of(conn);

	(void)now_us;
	s->last_rx_ms = now_ms;
	net_conn_touch(conn, now_ms);
	if (s->under == MQTT_UNDER_UNKNOWN &&
	    n > 0)
		s->under = data[0] == 'G' ? MQTT_UNDER_UPGRADE : MQTT_UNDER_NOTHING;
	if (s->under == MQTT_UNDER_UPGRADE)
		upgrade_input(actx, conn, data, n, now_ms);
	else if (s->under == MQTT_UNDER_WEBSOCKET)
		ws_input(actx, conn, data, n, now_ms);
	else
	{
		n = MIN(n, (u32)sizeof(s->rx) - s->rx_len);
		memcpy(s->rx + s->rx_len, data, n);
		s->rx_len += n;
		process(actx, conn, now_ms);
	}
}

static void
broker_eof(void* actx, net_conn_t* conn, u64 now_ms)
{
	(void)actx;
	(void)conn;
	(void)now_ms;
}

/* The moment the session times out: no CONNECT in time, or a silence of 1.5 keep-alives. */
static u64
session_expiry(const mqtt_broker_adapter_t* broker, const mqtt_session_t* s)
{
	if (!s->up)
		return s->opened_ms + (broker->options.connect_timeout_ms ? broker->options.connect_timeout_ms
									  : (u64)MQTT_BROKER_CONNECT_S * 1000);
	return s->keepalive_ms > 0 ? s->last_rx_ms + s->keepalive_ms : 0;
}

static u64
broker_deadline(void* actx, net_conn_t* conn, u64 now_ms)
{
	const mqtt_session_t*	s = session_of(conn);
	u64			at = session_expiry(actx, s);

	(void)now_ms;
	for (u32 i = 0; i < s->ack_count; i++)
	{
		if (at == 0 ||
		    s->acks[i].due_ms < at)
			at = s->acks[i].due_ms;	/* a held acknowledgement wakes the medium when it is due */
	}
	for (u32 i = 0; window_full(s) && i < s->inflight_count; i++)
	{
		if (at == 0 ||
		    s->inflight[i].expires_ms < at)
			at = s->inflight[i].expires_ms;	/* a full window opens again then */
	}
	return at;
}

static void
broker_tick(void* actx, net_conn_t* conn, u64 now_ms, u64 now_us)
{
	mqtt_session_t*	s = session_of(conn);
	u64		at = session_expiry(actx, s);

	(void)now_us;
	if (s->rx_len > 0 &&
	    s->up &&
	    !s->close_req)
		process(actx, conn, now_ms);	/* what waited behind a SUBSCRIBE's retained messages */
	if (at == 0 ||
	    now_ms < at ||
	    s->close_req)
		return;
	LOG_INFO("mqtt client %s: %s, closing", conn->peer ? conn->peer : "?",
		 s->up ? "keep-alive expired" : "no CONNECT in time");
	s->close_req    = true;
	s->close_reason = NET_CLOSE_IDLE_TIMEOUT;
}

static bool
broker_busy(void* actx, net_conn_t* conn)
{
	(void)actx;
	(void)conn;
	return false;	/* nothing is upstream: the client is read while packets are queued */
}

/* The device faults of one publish, decided once with the rng of the broker; false when it is suppressed. */
static bool
fault_allows(mqtt_broker_adapter_t* broker, device_t* dev, u64 now_ms, u8* frame, u32 len,
	     fault_decision_t* decision)
{
	fault_set_t	faults = device_effective_faults(dev);

	*decision = fault_decide_at(&faults, &broker->rng, &dev->fault_runtime, now_ms, dev->start_ms);
	if (decision->exception_code != 0 ||
	    decision->drop ||
	    decision->sensor_disconnect)
	{
		broker->dropped_fault++;
		return false;
	}
	if (decision->corrupt != FAULT_CORRUPT_NONE &&
	    len > 0)
		frame[len - 1] ^= 0xFF;
	return true;
}

/* A packet id no publish in flight of this session has. */
static u16
free_id(mqtt_session_t* s)
{
	for (;;)
	{
		u32	i;

		s->last_id = (u16)(s->last_id == 0xFFFF ? 1 : s->last_id + 1);
		for (i = 0; i < s->inflight_count; i++)
		{
			if (s->inflight[i].id == s->last_id)
				break;
		}
		if (i == s->inflight_count)
			return s->last_id;
	}
}

/* Turns a message into the packet of this session and puts it into the empty queue. False when it expired,
 * is larger than the client takes, or the frame hook dropped it. */
static bool
put_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, const u8* message, u32 size,
	    u64 now_ms, bool resend)
{
	u8	frame[MQTT_BROKER_MESSAGE_MAX];
	u32	len = mqtt5_publish_wire(message, size, frame, sizeof(frame), s->v5, now_seconds(now_ms), resend);

	if (len == 0 ||
	    (s->max_packet > 0 && len > s->max_packet))
		return false;
	len = net_frame_trace(broker->options.obs, NET_FRAME_SENT, nc->peer, frame, len, sizeof(frame));
	if (len == 0 ||
	    len + 4 > sizeof(s->tx))
		return false;
	tx_put(s, WEBSOCKET_BINARY, frame, len);	/* the queue is empty: a publish is its head */
	s->tx_sent     = 0;
	s->publish_len = s->tx_len;
	broker->publishes_out++;
	broker->packets[1][MQTT_PUBLISH >> 4]++;
	return true;
}

/* Sends a message with a new packet id when its QoS asks for one, and holds it until it is acknowledged. */
static bool
send_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u8* message, u32 len,
	     u64 due_ms, u64 now_ms)
{
	u8	qos = (message[0] >> 1) & 3;
	u16	id = 0;

	if (qos > 0)
	{
		id = free_id(s);
		mqtt_publish_set_id(message, len, id);
	}
	if (!put_publish(broker, nc, s, message, len, now_ms, false))
		return false;
	s->tx_due_ms = due_ms;
	if (qos > 0)
	{
		s->inflight[s->inflight_count].id         = id;
		s->inflight[s->inflight_count].await      = qos == 1 ? MQTT_PUBACK : MQTT_PUBREC;
		s->inflight[s->inflight_count].expires_ms = (due_ms ? due_ms : now_ms) + (u64)MQTT_BROKER_ACK_S * 1000;
		s->inflight_count++;
		if (s->persistent &&
		    len <= sizeof(s->unacked) - s->unacked_len)
		{
			memcpy(s->unacked + s->unacked_len, message, len);
			s->unacked_len += len;
		}
	}
	return true;
}

/* Puts the next publish of the old connection into the empty queue again, with the DUP flag. */
static bool
build_resend(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s)
{
	while (s->resend_off < s->resend_end)
	{
		u8		message[MQTT_BROKER_MESSAGE_MAX];
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;

		if (mqtt_packet_split(s->unacked + s->resend_off, s->resend_end - s->resend_off, &first, &body,
				      &body_len, &used) != 1 ||
		    used > sizeof(message))
			break;
		memcpy(message, s->unacked + s->resend_off, used);
		s->resend_off += used;
		message[0] |= 0x08;
		if (!put_publish(broker, nc, s, message, used, os_now_ms(), true))
			continue;
		s->tx_due_ms = 0;
		return true;
	}
	s->resend_off = s->resend_end;
	return false;
}

/* Frees the places of the publishes that were not acknowledged in time. */
static void
expire_inflight(mqtt_session_t* s, u64 now_ms)
{
	for (u32 i = s->inflight_count; i > 0; i--)
	{
		if (s->inflight[i - 1].expires_ms > now_ms)
			continue;
		LOG_DEBUG("mqtt client %s: publish %u was not acknowledged", s->client_id, s->inflight[i - 1].id);
		inflight_remove(s, i - 1);
	}
}

/* Builds the publish of the next point a session is owed (the retained ones first), from the value the
 * point has now, and queues it as the only packet. False when nothing is due or every due publish was
 * suppressed. */
static bool
build_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	for (;;)
	{
		const mqtt_published_t*	at;
		const point_t*		point;
		watch_event_t		event;
		fault_decision_t	decision;
		char			path[DEVICE_MQTT_PATH_MAX];
		char			payload[MQTT_BROKER_PAYLOAD_MAX];
		u8			frame[MQTT_BROKER_FRAME_MAX];
		u32			i = bit_next(s->retained_due, broker->point_count, s->scan);
		bool			retained = i < broker->point_count;
		u32			len;

		if (!retained)
			i = bit_next(s->live_due, broker->point_count, s->scan);
		if (i >= broker->point_count)
			return false;
		bit_clear(s->retained_due, i);
		bit_clear(s->live_due, i);	/* the value sampled now covers both */
		s->scan = i + 1;
		at = &broker->points[i];
		point = &at->dev->points[at->index];
		watch_sample(at->dev, at->index, &event);
		device_mqtt_path(at->dev->mqtt_prefix, point->mqtt_topic, path);
		len = mqtt5_message(frame, sizeof(frame), path, NULL, 0, (const u8*)payload,
				    mqtt_event_payload(&event, payload, sizeof(payload)), retained);
		if (len > 0)
			len = mqtt_publish_set_qos(frame, len, sizeof(frame), granted(s, path), 0);
		if (len == 0 ||
		    !fault_allows(broker, at->dev, now_ms, frame, len, &decision))
			continue;
		if (!send_publish(broker, nc, s, frame, len,
				  decision.delay_ms > 0 ? now_ms + decision.delay_ms : 0, now_ms))
			continue;	/* the frame hook dropped it */
		broker->retained_out += retained ? 1 : 0;
		broker->delayed      += decision.delay_ms > 0 ? 1 : 0;
		if (decision.restart)
			device_restart(at->dev, now_ms);
		return true;
	}
}

/* Moves the oldest relayed message into the empty queue. False when there is none or the frame hook
 * dropped all of them. */
static bool
build_relayed(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	while (s->relay_len > 0)
	{
		u8		frame[MQTT_BROKER_MESSAGE_MAX];
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;

		if (mqtt_packet_split(s->relay, s->relay_len, &first, &body, &body_len, &used) != 1)
		{
			s->relay_len = 0;
			return false;
		}
		memcpy(frame, s->relay, used);
		memmove(s->relay, s->relay + used, s->relay_len - used);
		s->relay_len -= used;
		if (!send_publish(broker, nc, s, frame, used, 0, now_ms))
			continue;
		return true;
	}
	return false;
}

/* Moves the next retained message of the store that the session is owed into the empty queue. */
static bool
build_stored(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	for (u32 i = 0; broker->stored && i < MQTT_BROKER_RETAINED; i++)
	{
		u8	frame[sizeof(broker->stored[i].frame)];
		u32	len = broker->stored[i].len;
		char	topic[MQTT_TOPIC_MAX + 1];

		if (!(s->stored_due & (1u << i)))
			continue;
		s->stored_due &= ~(1u << i);
		if (!stored_topic(&broker->stored[i], topic))
			continue;
		memcpy(frame, broker->stored[i].frame, len);
		len = mqtt_publish_set_qos(frame, len, sizeof(frame), MIN(broker->stored[i].qos, granted(s, topic)), 0);
		if (len == 0 ||
		    !send_publish(broker, nc, s, frame, len, 0, now_ms))
			continue;
		broker->retained_out++;
		return true;
	}
	s->stored_due = 0;
	return false;
}

/* Builds the next `$SYS` message the session is owed into the empty queue. */
static bool
build_sys(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	u32	due = s->sys_retained | s->sys_live;

	for (u32 i = 0; i < MQTT_BROKER_SYS_COUNT; i++)
	{
		char	value[32];
		u8	frame[96];
		bool	retained = (s->sys_retained & (1u << i)) != 0;
		u32	len;

		if (!(due & (1u << i)))
			continue;
		s->sys_retained &= ~(1u << i);
		s->sys_live     &= ~(1u << i);
		sys_value(broker, i, now_ms, value, sizeof(value));
		len = mqtt5_message(frame, sizeof(frame), SYS_TOPICS[i], NULL, 0, (const u8*)value, (u32)strlen(value),
				    retained);
		if (len == 0)
			continue;
		if (!send_publish(broker, nc, s, frame, len, 0, now_ms))
			continue;
		broker->retained_out += retained ? 1 : 0;
		return true;
	}
	return false;
}

/* Fills the empty queue with the next publish owed: relayed messages and points take turns. */
static void
next_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	if (s->resend_off < s->resend_end &&
	    build_resend(broker, nc, s))
		return;
	if (window_full(s))
		return;		/* nothing overtakes what waits for a place */
	if (s->stored_due &&
	    build_stored(broker, nc, s, now_ms))
		return;
	if ((s->sys_retained || s->sys_live) &&
	    build_sys(broker, nc, s, now_ms))
		return;
	s->relay_turn = !s->relay_turn;
	if (s->relay_turn &&
	    build_relayed(broker, nc, s, now_ms))
		return;
	if (!build_publish(broker, nc, s, now_ms))
		(void)build_relayed(broker, nc, s, now_ms);
}

/* The first packet of the queue, as the medium writes it; with the queue empty, the next publish owed. */
static bool
broker_reply(void* actx, net_conn_t* conn, net_reply_t* out)
{
	mqtt_session_t*	s = session_of(conn);
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u8		first = 0;

	if (s->up &&
	    !s->close_req &&
	    !s->close_after_tx &&
	    s->http_len == 0)
	{
		u64	now_ms = os_now_ms();

		release_acks(actx, conn, s, now_ms);
		expire_inflight(s, now_ms);
		if (s->tx_len == 0)
			next_publish(actx, conn, s, now_ms);
	}
	if (s->tx_len == 0)
		return false;
	if (s->http_len > 0)
		used = s->http_len;
	else if (s->under == MQTT_UNDER_WEBSOCKET)
	{
		websocket_frame_t	f;
		u32			head = websocket_header_parse(s->tx, s->tx_len, &f);

		if (head == 0)
			return false;
		used = head + (u32)f.len;
	}
	else if (mqtt_packet_split(s->tx, s->tx_len, &first, &body, &body_len, &used) != 1)
		return false;
	*out = (net_reply_t){ .buf = s->tx, .len = used, .sent = s->tx_sent,
			      .due_ms = s->publish_len > 0 ? s->tx_due_ms : 0 };
	return true;
}

static void
broker_reply_sent(void* actx, net_conn_t* conn, u32 n)
{
	mqtt_session_t*	s = session_of(conn);
	net_reply_t	head;

	if (!broker_reply(actx, conn, &head))
		return;
	s->tx_sent += n;
	if (s->tx_sent < head.len)
		return;
	memmove(s->tx, s->tx + head.len, s->tx_len - head.len);
	s->tx_len  -= head.len;
	s->tx_sent  = 0;
	s->http_len = 0;
	if (s->publish_len > 0)		/* a publish is always the head: it is built into an empty queue */
	{
		s->publish_len = 0;
		s->tx_due_ms   = 0;
	}
}

static bool
broker_close_requested(void* actx, net_conn_t* conn)
{
	mqtt_session_t*	s = session_of(conn);

	(void)actx;
	return s->close_req ||
	       (s->close_after_tx && s->tx_len == 0);
}

static net_close_reason_t
broker_close_reason(void* actx, net_conn_t* conn)
{
	mqtt_session_t*	s = session_of(conn);

	(void)actx;
	return s->close_reason != NET_CLOSE_NONE ? s->close_reason : NET_CLOSE_PEER;
}

static const net_proto_t broker_proto = {
	.name		 = "mqtt-broker",
	.duplex		 = true,
	.open		 = broker_open,
	.close		 = broker_close,
	.rx_room	 = broker_rx_room,
	.feed		 = broker_feed,
	.eof		 = broker_eof,
	.deadline	 = broker_deadline,
	.tick		 = broker_tick,
	.busy		 = broker_busy,
	.reply		 = broker_reply,
	.reply_sent	 = broker_reply_sent,
	.close_requested = broker_close_requested,
	.close_reason	 = broker_close_reason,
};

const net_proto_t*
mqtt_broker_adapter_proto(void)
{
	return &broker_proto;
}

/* Marks point @p i as changed for every session subscribed to it. */
static void
mark_live(mqtt_broker_adapter_t* broker, u32 i)
{
	for (u32 k = 0; k < broker->session_count; k++)
	{
		mqtt_session_t*	s = &broker->sessions[k];

		if (s->up &&
		    bit_test(s->subscribed, i))
			bit_set(s->live_due, i);
	}
	for (u32 k = 0; broker->kept && k < MQTT_BROKER_KEPT; k++)
	{
		if (broker->kept[k].used &&
		    bit_test(broker->kept[k].watched, i))
			bit_set(broker->kept[k].live_due, i);
	}
}

/* watch_poll callback: sets bits and always takes the change, so no session holds the watch up. */
static bool
on_change(void* user, const watch_event_t* event)
{
	mqtt_broker_adapter_t*	broker = user;

	for (u32 d = 0; d < broker->watch->device_count; d++)
	{
		u32	i;

		if (broker->watch->devices[d].dev != event->dev)
			continue;
		i = broker->point_of[broker->device_base[d] + event->index];
		if (i != MQTT_BROKER_POINTS_MAX)
			mark_live(broker, i);
		break;
	}
	return true;
}

/* Builds the watch and the table of published points in the arena that is free; false when it cannot. */
static bool
build_table(mqtt_broker_adapter_t* broker, device_t* const* devices, u32 count, u32 side)
{
	arena_t*	arena = broker->arena[side];
	u32		total = 0;
	u32		published = 0;
	watch_t*	watch;

	arena_clear(arena);
	watch = watch_new(arena, devices, count);
	if (!watch)
		return false;
	for (u32 d = 0; d < count; d++)
		total += devices[d]->point_count;
	broker->points      = ARENA_PUSH_ARRAY_ALIGNED(arena, mqtt_published_t, total ? total : 1, 8);
	broker->point_of    = ARENA_PUSH_ARRAY(arena, u32, total ? total : 1);
	broker->device_base = ARENA_PUSH_ARRAY(arena, u32, count);
	if (!broker->points ||
	    !broker->point_of ||
	    !broker->device_base)
		return false;
	total = 0;
	for (u32 d = 0; d < count; d++)
	{
		broker->device_base[d] = total;
		for (u32 i = 0; i < devices[d]->point_count; i++)
		{
			const point_t*	point = &devices[d]->points[i];

			broker->point_of[total + i] = MQTT_BROKER_POINTS_MAX;
			if (!point->mqtt_topic ||
			    !devices[d]->mqtt_prefix[0] ||
			    !point->readable)
				continue;
			if (published == MQTT_BROKER_POINTS_MAX)
			{
				LOG_WARN("mqtt broker: more than %u published points, the rest are not served",
					 (unsigned)MQTT_BROKER_POINTS_MAX);
				continue;
			}
			broker->point_of[total + i]      = published;
			broker->points[published++]      = (mqtt_published_t){ .dev = devices[d], .index = i };
		}
		total += devices[d]->point_count;
	}
	broker->point_count = published;
	broker->watch       = watch;
	broker->side        = side;
	return true;
}

void
mqtt_broker_adapter_poll(mqtt_broker_adapter_t* broker, u64 now_ms)
{
	device_t* const*	devices = broker->options.devices;
	u32			count = broker->options.device_count ? *broker->options.device_count : 0;

	if (broker->started_ms == 0)
	{
		broker->started_ms  = now_ms;
		broker->sys_next_ms = now_ms + (u64)MQTT_BROKER_SYS_S * 1000;
	}
	if (now_ms >= broker->sys_next_ms)
	{
		broker->sys_next_ms = now_ms + (u64)MQTT_BROKER_SYS_S * 1000;
		for (u32 k = 0; k < broker->session_count; k++)
		{
			mqtt_session_t*	s = &broker->sessions[k];

			for (u32 i = 0; s->up && i < MQTT_BROKER_SYS_COUNT; i++)
			{
				if (session_wants(s, SYS_TOPICS[i]))
					s->sys_live |= 1u << i;
			}
		}
	}
	kept_expire(broker, now_ms);
	if (devices == NULL ||
	    count == 0 ||
	    (broker->watch && now_ms == broker->last_poll_ms))	/* devices move in milliseconds: once per ms is enough */
		return;
	broker->last_poll_ms = now_ms;
	if (!broker->watch ||
	    !watch_covers(broker->watch, devices, count))
	{
		u32		side = broker->watch ? 1 - broker->side : 0;
		watch_t*	old = broker->watch;

		if (!broker->arena[side])
			broker->arena[side] = ARENA_ALLOC();
		if (!broker->arena[side] ||
		    !build_table(broker, devices, count, side))
		{
			LOG_WARN("mqtt broker: out of memory while watching the devices");
			return;
		}
		if (old)
			watch_carry(broker->watch, old);
		/* The table changed: the bits of the sessions are over the old one. Every session is owed the
		 * current value of what it is subscribed to, which loses nothing that was pending. */
		for (u32 k = 0; k < broker->session_count; k++)
		{
			mqtt_session_t*	s = &broker->sessions[k];

			if (!s->up)
				continue;
			resubscribe(broker, s);
			memset(s->retained_due, 0, sizeof(s->retained_due));
			memcpy(s->live_due, s->subscribed, sizeof(s->live_due));
		}
		for (u32 k = 0; broker->kept && k < MQTT_BROKER_KEPT; k++)
		{
			if (!broker->kept[k].used)
				continue;
			kept_watch(broker, &broker->kept[k]);
			memcpy(broker->kept[k].live_due, broker->kept[k].watched, sizeof(broker->kept[k].live_due));
		}
	}
	(void)watch_poll(broker->watch, now_ms, on_change, broker);
}

int
mqtt_broker_adapter_wait_ms(const mqtt_broker_adapter_t* broker, u64 now_ms)
{
	u64	next = 0;

	for (u32 i = 0; broker->kept && i < MQTT_BROKER_KEPT; i++)
	{
		const mqtt_kept_t*	k = &broker->kept[i];
		u64			at = k->will_len > 0 ? k->will_due_ms : 0;

		if (!k->used)
			continue;
		if (k->expires_ms != 0 &&
		    (at == 0 || k->expires_ms < at))
			at = k->expires_ms;
		if (at != 0 &&
		    (next == 0 || at < next))
			next = at;
	}
	if (next == 0)
		return -1;
	return next <= now_ms ? 0 : (int)MIN(next - now_ms, (u64)INT32_MAX);
}

bool
mqtt_broker_adapter_subscribed(const mqtt_broker_adapter_t* broker)
{
	for (u32 k = 0; k < broker->session_count; k++)
	{
		if (broker->sessions[k].up &&
		    broker->sessions[k].filter_count > 0)
			return true;
	}
	return false;
}

void
mqtt_broker_adapter_close(mqtt_broker_adapter_t* broker)
{
	broker->watch       = NULL;
	broker->points      = NULL;
	broker->point_of    = NULL;
	broker->device_base = NULL;
	broker->point_count = 0;
	for (u32 i = 0; i < 2; i++)
	{
		if (broker->arena[i])
			arena_release(broker->arena[i]);
		broker->arena[i] = NULL;
	}
}

bool
mqtt_broker_adapter_init(mqtt_broker_adapter_t* broker, const mqtt_broker_options_t* options,
			 mqtt_session_t* sessions, u32 count)
{
	const char*	login_error = mqtt_login_error(options->username, options->password);

	memset(broker, 0, sizeof(*broker));
	if (login_error)
	{
		LOG_WARN("mqtt broker: %s", login_error);
		return false;
	}
	broker->options       = *options;
	broker->sessions      = sessions;
	broker->session_count = count;
	if (options->username)
		snprintf(broker->username, sizeof(broker->username), "%s", options->username);
	if (options->password)
		snprintf(broker->password, sizeof(broker->password), "%s", options->password);
	broker->options.username = NULL;	/* the copies above are the login now */
	broker->options.password = NULL;
	rng_seed(&broker->rng, options->seed);
	return true;
}

/* The names of the control packet types, by the high nibble of the first byte. */
static const char* const PACKET_NAMES[16] = {
	[1] = "connect", [2] = "connack", [3] = "publish", [4] = "puback", [5] = "pubrec", [6] = "pubrel",
	[7] = "pubcomp", [8] = "subscribe", [9] = "suback", [10] = "unsubscribe", [11] = "unsuback",
	[12] = "pingreq", [13] = "pingresp", [14] = "disconnect",
};

static void
render_metrics(const void* section, char* out, u32 size, u32* used)
{
	const mqtt_broker_adapter_t*	broker = section;
	static const char* const	DIRECTIONS[2] = { "received", "sent" };
	u32				sessions = 0;

	for (u32 i = 0; i < broker->session_count; i++)
		sessions += broker->sessions[i].up ? 1 : 0;
	net_obs_put(out, size, used, "# HELP elk_mqtt_sessions Clients connected to the MQTT broker.\n"
				     "# TYPE elk_mqtt_sessions gauge\nelk_mqtt_sessions %u\n", sessions);
	net_obs_put(out, size, used, "# HELP elk_mqtt_packets_total MQTT control packets, by type and direction.\n"
				     "# TYPE elk_mqtt_packets_total counter\n");
	for (u32 d = 0; d < 2; d++)
	{
		for (u32 t = 0; t < 16; t++)
		{
			if (PACKET_NAMES[t])
				net_obs_put(out, size, used, "elk_mqtt_packets_total{type=\"%s\",direction=\"%s\"} %llu\n",
					    PACKET_NAMES[t], DIRECTIONS[d], (unsigned long long)broker->packets[d][t]);
		}
	}
	net_obs_put(out, size, used, "# HELP elk_mqtt_publishes_total PUBLISH packets, by direction.\n"
				     "# TYPE elk_mqtt_publishes_total counter\n"
				     "elk_mqtt_publishes_total{direction=\"received\"} %llu\n"
				     "elk_mqtt_publishes_total{direction=\"sent\"} %llu\n",
		    (unsigned long long)broker->publishes_in, (unsigned long long)broker->publishes_out);
	net_obs_put(out, size, used, "# HELP elk_mqtt_writes_total PUBLISH packets of clients, by what became of them.\n"
				     "# TYPE elk_mqtt_writes_total counter\n");
	for (u32 r = 0; r < MQTT_WRITE_COUNT; r++)
		net_obs_put(out, size, used, "elk_mqtt_writes_total{result=\"%s\"} %llu\n",
			    mqtt_write_result_name((mqtt_write_result_t)r), (unsigned long long)broker->writes[r]);
	net_obs_put(out, size, used, "# HELP elk_mqtt_suppressed_total Packets a device fault suppressed, by reason.\n"
				     "# TYPE elk_mqtt_suppressed_total counter\n"
				     "elk_mqtt_suppressed_total{reason=\"publish\"} %llu\n"
				     "elk_mqtt_suppressed_total{reason=\"acknowledgement\"} %llu\n",
		    (unsigned long long)broker->dropped_fault, (unsigned long long)broker->acks_dropped);
	net_obs_put(out, size, used, "# HELP elk_mqtt_relayed_total Messages of clients at topics that are no point, per subscriber.\n"
				     "# TYPE elk_mqtt_relayed_total counter\n"
				     "elk_mqtt_relayed_total{result=\"queued\"} %llu\n"
				     "elk_mqtt_relayed_total{result=\"dropped\"} %llu\n",
		    (unsigned long long)broker->relayed, (unsigned long long)broker->relay_dropped);
	{
		u32	stored = 0;

		for (u32 i = 0; broker->stored && i < MQTT_BROKER_RETAINED; i++)
			stored += broker->stored[i].len ? 1 : 0;
		net_obs_put(out, size, used, "# HELP elk_mqtt_retained_messages Retained messages of topics that are no point.\n"
					     "# TYPE elk_mqtt_retained_messages gauge\nelk_mqtt_retained_messages %u\n", stored);
		net_obs_put(out, size, used, "# HELP elk_mqtt_retained_dropped_total Retained messages that found the store full.\n"
					     "# TYPE elk_mqtt_retained_dropped_total counter\nelk_mqtt_retained_dropped_total %llu\n",
			    (unsigned long long)broker->stored_dropped);
	}
}

void
mqtt_broker_attach_metrics(net_obs_t* obs, const mqtt_broker_adapter_t* broker)
{
	obs->section.user        = (void*)broker;
	obs->section.render_head = render_metrics;
	obs->section.render_tail = NULL;
}
