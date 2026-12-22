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
	if (s->tx_len - s->publish_len + len > MQTT_BROKER_CTRL_MAX)
	{
		violation(broker, nc, "does not read its packets");
		return false;
	}
	memcpy(s->tx + s->tx_len, frame, len);
	s->tx_len += len;
	broker->packets[1][frame[0] >> 4]++;
	return true;
}

/* Refuses a CONNECT: CONNACK with @p code, then the connection closes. */
static void
refuse(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 code)
{
	mqtt_session_t*	s = session_of(nc);
	u8		frame[4];

	broker->refused++;
	LOG_INFO("mqtt client %s refused: %s", nc->peer ? nc->peer : "?", mqtt_connack_text(code));
	if (queue(broker, nc, frame, sizeof(frame), mqtt_connack_frame(frame, sizeof(frame), false, code)))
		s->close_after_tx = true;
}

static void
handle_connect(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	mqtt_connect_t	c;
	u8		frame[4];

	if (!mqtt_parse_connect(first, body, len, &c))
	{
		violation(broker, nc, "sent a malformed CONNECT");
		return;
	}
	if (c.level != 4)
	{
		refuse(broker, nc, 1);
		return;
	}
	if (c.client_id_len > MQTT_ID_MAX ||
	    !c.clean_session)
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
	if (c.client_id_len == 0)
		snprintf(s->client_id, sizeof(s->client_id), "elk-%u", ++broker->anonymous_ids);
	else
	{
		memcpy(s->client_id, c.client_id, c.client_id_len);
		s->client_id[c.client_id_len] = '\0';
	}
	/* A client id lives once: the older session of the same id is closed (3.1.1, 3.1.4). */
	for (u32 i = 0; i < broker->session_count; i++)
	{
		mqtt_session_t*	other = &broker->sessions[i];

		if (other == s ||
		    !other->up ||
		    other->close_req ||
		    strcmp(other->client_id, s->client_id) != 0)
			continue;
		LOG_INFO("mqtt client id '%s' connected again, closing the older session", s->client_id);
		other->close_req    = true;
		other->close_reason = NET_CLOSE_PEER;
		broker->takeovers++;
	}
	if (!queue(broker, nc, frame, sizeof(frame), mqtt_connack_frame(frame, sizeof(frame), false, 0)))
		return;
	if (c.has_will)
	{
		char	topic[MQTT_TOPIC_MAX + 1];

		memcpy(topic, c.will_topic, c.will_topic_len);
		topic[c.will_topic_len] = '\0';
		s->will_len = mqtt_publish_frame(s->will, sizeof(s->will), topic, c.will_message, c.will_message_len,
						 c.will_retain);
	}
	s->up          = true;
	s->keepalive_ms = (u64)c.keepalive_s * 1500;
	s->last_rx_ms  = now_ms;
	broker->connects++;
	LOG_DEBUG("mqtt client %s connected as '%s' (keep-alive %us)", nc->peer ? nc->peer : "?", s->client_id,
		  c.keepalive_s);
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
	u8		frame[4 + MQTT_BROKER_SUBSCRIBE_MAX];
	u32		n = 0;

	if (!mqtt_parse_subscribe(first, body, len, &sub) ||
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

		codes[n++] = 0x80;
		if (!mqtt_filter_ok((const char*)f.filter, f.filter_len))
			continue;
		for (u32 i = 0; i < s->filter_count; i++)
		{
			if (strlen(s->filters[i]) == f.filter_len &&
			    memcmp(s->filters[i], f.filter, f.filter_len) == 0)
				at = i;
		}
		if (at == MQTT_BROKER_FILTERS &&
		    s->filter_count < MQTT_BROKER_FILTERS)
		{
			at = s->filter_count++;
			memcpy(s->filters[at], f.filter, f.filter_len);
			s->filters[at][f.filter_len] = '\0';
		}
		if (at == MQTT_BROKER_FILTERS)
			continue;
		codes[n - 1] = 0;	/* QoS 0 is granted whatever was asked */
		resubscribe(broker, s);
		owe_retained(broker, s, s->filters[at]);
	}
	(void)queue(broker, nc, frame, sizeof(frame), mqtt_suback_frame(frame, sizeof(frame), sub.packet_id, codes, n));
}

static void
handle_unsubscribe(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len)
{
	mqtt_session_t*	s = session_of(nc);
	mqtt_subscribe_t sub;
	mqtt_filter_t	f;
	u32		offset = 0;
	u8		frame[4];

	if (!mqtt_parse_subscribe(first, body, len, &sub) ||
	    !sub.unsubscribe)
	{
		violation(broker, nc, "sent a malformed UNSUBSCRIBE");
		return;
	}
	while (mqtt_filter_next(&sub, &offset, &f))
	{
		for (u32 i = 0; i < s->filter_count; i++)
		{
			if (strlen(s->filters[i]) != f.filter_len ||
			    memcmp(s->filters[i], f.filter, f.filter_len) != 0)
				continue;
			memcpy(s->filters[i], s->filters[s->filter_count - 1], sizeof(s->filters[i]));
			s->filter_count--;
			break;
		}
	}
	resubscribe(broker, s);
	(void)queue(broker, nc, frame, sizeof(frame), mqtt_unsuback_frame(frame, sizeof(frame), sub.packet_id));
}

/* Queues the acknowledgement of a write (or holds it back for a delay fault) after the device faults of
 * its point were decided: `error` and `drop` suppress it, `corrupt` flips its last byte. */
static void
acknowledge(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 type, u16 packet_id,
	    const fault_decision_t* decision, u64 now_ms)
{
	mqtt_session_t*	s = session_of(nc);
	u8		frame[4];

	if (!mqtt_puback_frame(frame, sizeof(frame), type, packet_id))
		return;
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
		(void)queue(broker, nc, frame, sizeof(frame), sizeof(frame));
		return;
	}
	if (s->ack_count == MQTT_BROKER_ACKS)
	{
		broker->acks_dropped++;
		return;
	}
	memcpy(s->acks[s->ack_count].frame, frame, sizeof(frame));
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
		u8	frame[4];

		if (s->acks[i].due_ms > now_ms)
		{
			i++;
			continue;
		}
		memcpy(frame, s->acks[i].frame, sizeof(frame));
		memmove(&s->acks[i], &s->acks[i + 1], (s->ack_count - i - 1) * sizeof(s->acks[0]));
		s->ack_count--;
		(void)queue(broker, nc, frame, sizeof(frame), sizeof(frame));
	}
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

/* Writes the point a PUBLISH names, as a Modbus client write of the same value would. Returns what became
 * of it; @p dev is the device written (NULL for a topic that is no point) and @p decision its faults. */
static mqtt_write_result_t
apply_write(mqtt_broker_adapter_t* broker, const mqtt_publish_t* p, u64 now_ms, device_t** dev_out,
	    fault_decision_t* decision)
{
	char		path[MQTT_TOPIC_MAX + 1];
	char		text[2 * DEVICE_MAX_STRING_REGISTERS + 1];
	u16		words[DEVICE_MAX_STRING_REGISTERS];
	device_t*	dev;
	const point_t*	point;
	u32		index = 0;
	u32		count = broker->options.device_count ? *broker->options.device_count : 0;
	val_t		value = { 0 };
	bool		is_text;
	client_write_t	check;

	memcpy(path, p->topic, p->topic_len);
	path[p->topic_len] = '\0';
	dev = (device_t*)device_mqtt_find(broker->options.devices, count, path, NULL, &index);
	if (!dev)
		return MQTT_WRITE_UNKNOWN_TOPIC;
	/* The faults of a device are decided once per request, whatever came of it. */
	{
		fault_set_t	faults = device_effective_faults(dev);

		*decision = fault_decide_at(&faults, &broker->rng, &dev->fault_runtime, now_ms, dev->start_ms);
	}
	*dev_out = dev;
	point   = &dev->points[index];
	is_text = point->type == VT_STRING;
	if (!is_text &&
	    !payload_value(point, p->payload, p->payload_len, &value))
		return MQTT_WRITE_BAD_PAYLOAD;
	check = device_client_write_check(dev, index, is_text ? NULL : &value, p->payload_len);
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
		memcpy(text, p->payload, p->payload_len);
	{
		device_access_t	access = { .protocol = ACCESS_MQTT, .write = true, .space = point->space,
					   .address = point->space == SPACE_NONE ? 0 : point->address,
					   .count = point_width(point), .values = words, .target = ACCESS_TABLE };

		hook_words(point, &value, text, p->payload_len, words);
		if (dev->access_fn &&
		    dev->access_fn(dev->access_user, dev, &access) != 0)
			return MQTT_WRITE_VETOED;
		if (!(is_text ? device_client_write_text(dev, index, text, p->payload_len)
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

/* Keeps the retained message of a topic that is no point; an empty one forgets the topic. */
static void
store(mqtt_broker_adapter_t* broker, const mqtt_publish_t* p)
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
		if (!stored_topic(&broker->stored[i], topic))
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
	broker->stored[slot].len = mqtt_publish_frame(broker->stored[slot].frame, sizeof(broker->stored[slot].frame),
						      topic, p->payload, p->payload_len, true);
}

/* Queues a message of a client at a topic that is no point for every session subscribed to it. */
static void
relay(mqtt_broker_adapter_t* broker, const mqtt_publish_t* p)
{
	char	topic[MQTT_TOPIC_MAX + 1];
	u8	frame[MQTT_BROKER_RX_MAX + 5];
	u32	len;

	if (p->topic_len == 0 ||
	    p->topic_len > MQTT_TOPIC_MAX ||
	    p->topic[0] == '$')
		return;		/* `$` topics are the broker's own */
	memcpy(topic, p->topic, p->topic_len);
	topic[p->topic_len] = '\0';
	len = mqtt_publish_frame(frame, sizeof(frame), topic, p->payload, p->payload_len, false);
	if (len == 0)
		return;
	for (u32 k = 0; k < broker->session_count; k++)
	{
		mqtt_session_t*	to = &broker->sessions[k];

		if (!to->up ||
		    to->close_req ||
		    to->close_after_tx)
			continue;
		if (!session_wants(to, topic))
			continue;
		if (len > sizeof(to->relay) - to->relay_len)
		{
			broker->relay_dropped++;
			continue;
		}
		memcpy(to->relay + to->relay_len, frame, len);
		to->relay_len += len;
		broker->relayed++;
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

	if (!mqtt_parse_publish(first, body, len, &p))
	{
		violation(broker, nc, "sent a malformed PUBLISH");
		return;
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
	result = repeat ? MQTT_WRITE_OK : apply_write(broker, &p, now_ms, &dev, &decision);
	if (!repeat)
	{
		broker->writes[result]++;
		if (result == MQTT_WRITE_UNKNOWN_TOPIC)
		{
			if (p.retain)
				store(broker, &p);
			relay(broker, &p);
		}
		if (result != MQTT_WRITE_OK)
			LOG_DEBUG("mqtt client %s: publish at %.*s not written (%s)", nc->peer ? nc->peer : "?",
				  (int)p.topic_len, (const char*)p.topic, mqtt_write_result_name(result));
	}
	if (p.qos == 2 &&
	    !repeat)
		s->qos2_ids[s->qos2_count++] = p.packet_id;
	if (p.qos > 0 &&
	    !repeat)
		acknowledge(broker, nc, p.qos == 1 ? MQTT_PUBACK : MQTT_PUBREC, p.packet_id, &decision, now_ms);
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

	if (!mqtt_parse_ack(first, MQTT_PUBREL, body, len, &id))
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
			if (first != MQTT_DISCONNECT ||
			    len != 0)
				violation(broker, nc, "sent a malformed DISCONNECT");
			else
			{
				s->will_len     = 0;	/* a clean goodbye */
				s->close_req    = true;
				s->close_reason = NET_CLOSE_PEER;
			}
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
	       !s->close_after_tx &&
	       !retained_pending(s))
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
	(void)actx;
	memset(session_of(conn), 0, sizeof(mqtt_session_t));
	session_of(conn)->opened_ms   = now_ms;
	session_of(conn)->last_rx_ms  = now_ms;
}

/* Publishes the will of a session that ended without DISCONNECT, as a PUBLISH of the client would be. */
static void
publish_will(mqtt_broker_adapter_t* broker, mqtt_session_t* s)
{
	const u8*		body = NULL;
	u32			body_len = 0;
	u32			used = 0;
	u8			first = 0;
	mqtt_publish_t		p;
	fault_decision_t	decision = { 0 };
	device_t*		dev = NULL;
	u64			now_ms = os_now_ms();
	mqtt_write_result_t	result;

	if (mqtt_packet_split(s->will, s->will_len, &first, &body, &body_len, &used) != 1 ||
	    !mqtt_parse_publish(first, body, body_len, &p))
		return;
	s->up  = false;		/* the session that ended gets nothing of it */
	result = apply_write(broker, &p, now_ms, &dev, &decision);
	broker->writes[result]++;
	if (result == MQTT_WRITE_UNKNOWN_TOPIC)
	{
		if (p.retain)
			store(broker, &p);
		relay(broker, &p);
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

	if (s->will_len > 0 &&
	    !broker->closing)
		publish_will(broker, s);
	memset(session_of(conn), 0, sizeof(mqtt_session_t));
}

static u32
broker_rx_room(void* actx, net_conn_t* conn)
{
	(void)actx;
	return (u32)sizeof(session_of(conn)->rx) - session_of(conn)->rx_len;
}

static void
broker_feed(void* actx, net_conn_t* conn, const u8* data, u32 n, u64 now_ms, u64 now_us)
{
	mqtt_session_t*	s = session_of(conn);

	(void)now_us;
	n = MIN(n, (u32)sizeof(s->rx) - s->rx_len);
	memcpy(s->rx + s->rx_len, data, n);
	s->rx_len    += n;
	s->last_rx_ms = now_ms;
	net_conn_touch(conn, now_ms);
	process(actx, conn, now_ms);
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
	    !s->close_req &&
	    !retained_pending(s))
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
		len = mqtt_publish_frame(frame, sizeof(frame), path, (const u8*)payload,
					 mqtt_event_payload(&event, payload, sizeof(payload)), retained);
		if (len == 0 ||
		    !fault_allows(broker, at->dev, now_ms, frame, len, &decision))
			continue;
		len = net_frame_trace(broker->options.obs, NET_FRAME_SENT, nc->peer, frame, len, sizeof(frame));
		if (len == 0)
			continue;	/* the frame hook dropped it */
		memcpy(s->tx, frame, len);
		s->tx_len      = len;
		s->tx_sent     = 0;
		s->publish_len = len;
		s->tx_due_ms   = decision.delay_ms > 0 ? now_ms + decision.delay_ms : 0;
		broker->publishes_out++;
		broker->packets[1][MQTT_PUBLISH >> 4]++;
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
build_relayed(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s)
{
	while (s->relay_len > 0)
	{
		u8		frame[MQTT_BROKER_RX_MAX + 5];
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;
		u32		len;

		if (mqtt_packet_split(s->relay, s->relay_len, &first, &body, &body_len, &used) != 1)
		{
			s->relay_len = 0;
			return false;
		}
		memcpy(frame, s->relay, used);
		memmove(s->relay, s->relay + used, s->relay_len - used);
		s->relay_len -= used;
		len = net_frame_trace(broker->options.obs, NET_FRAME_SENT, nc->peer, frame, used, sizeof(frame));
		if (len == 0 ||
		    len > sizeof(s->tx))
			continue;
		memcpy(s->tx, frame, len);
		s->tx_len      = len;
		s->tx_sent     = 0;
		s->publish_len = len;
		s->tx_due_ms   = 0;
		broker->publishes_out++;
		broker->packets[1][MQTT_PUBLISH >> 4]++;
		return true;
	}
	return false;
}

/* Moves the next retained message of the store that the session is owed into the empty queue. */
static bool
build_stored(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s)
{
	for (u32 i = 0; broker->stored && i < MQTT_BROKER_RETAINED; i++)
	{
		u8	frame[sizeof(broker->stored[i].frame)];
		u32	len = broker->stored[i].len;

		if (!(s->stored_due & (1u << i)))
			continue;
		s->stored_due &= ~(1u << i);
		if (len == 0)
			continue;
		memcpy(frame, broker->stored[i].frame, len);
		len = net_frame_trace(broker->options.obs, NET_FRAME_SENT, nc->peer, frame, len, sizeof(frame));
		if (len == 0 ||
		    len > sizeof(s->tx))
			continue;
		memcpy(s->tx, frame, len);
		s->tx_len      = len;
		s->tx_sent     = 0;
		s->publish_len = len;
		s->tx_due_ms   = 0;
		broker->publishes_out++;
		broker->retained_out++;
		broker->packets[1][MQTT_PUBLISH >> 4]++;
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
		len = mqtt_publish_frame(frame, sizeof(frame), SYS_TOPICS[i], (const u8*)value, (u32)strlen(value),
					 retained);
		if (len == 0)
			continue;
		len = net_frame_trace(broker->options.obs, NET_FRAME_SENT, nc->peer, frame, len, sizeof(frame));
		if (len == 0)
			continue;
		memcpy(s->tx, frame, len);
		s->tx_len      = len;
		s->tx_sent     = 0;
		s->publish_len = len;
		s->tx_due_ms   = 0;
		broker->publishes_out++;
		broker->retained_out += retained ? 1 : 0;
		broker->packets[1][MQTT_PUBLISH >> 4]++;
		return true;
	}
	return false;
}

/* Fills the empty queue with the next publish owed: relayed messages and points take turns. */
static void
next_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, mqtt_session_t* s, u64 now_ms)
{
	if (s->stored_due &&
	    build_stored(broker, nc, s))
		return;
	if ((s->sys_retained || s->sys_live) &&
	    build_sys(broker, nc, s, now_ms))
		return;
	s->relay_turn = !s->relay_turn;
	if (s->relay_turn &&
	    build_relayed(broker, nc, s))
		return;
	if (!build_publish(broker, nc, s, now_ms))
		(void)build_relayed(broker, nc, s);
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
	    !s->close_after_tx)
	{
		u64	now_ms = os_now_ms();

		release_acks(actx, conn, s, now_ms);
		if (s->tx_len == 0)
			next_publish(actx, conn, s, now_ms);
	}
	if (s->tx_len == 0 ||
	    mqtt_packet_split(s->tx, s->tx_len, &first, &body, &body_len, &used) != 1)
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
	}
	(void)watch_poll(broker->watch, now_ms, on_change, broker);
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
