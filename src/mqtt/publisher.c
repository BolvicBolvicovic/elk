/**
 * @file
 * @brief MQTT 3.1.1 publisher: the net_out_proto_t adapter that publishes changed points to a
 *        broker (see mqtt/mqtt.h).
 */
#include "mqtt/mqtt.h"
#include "mqtt/mqtt_payload.h"
#include "device/fault.h"
#include "device/machine.h"
#include "os/os_time.h"
#include "mqtt/mqtt_write.h"
#include "util/log.h"
#include "vlib/macros.h"
#include "util/mqtt_wire.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief MQTT control packet types (the high nibble of the fixed header). */
enum
{
	MT_CONNACK	= 0x20,
	MT_PUBLISH	= 0x30,
	MT_PINGREQ	= 0xC0,
	MT_PINGRESP	= 0xD0,
};

/** @brief The full topic of a point: the broker root, then the device prefix and point topic. */
static u32
mt_full_topic(const mqtt_publisher_t* pub, const device_t* dev, const point_t* point,
	      char out[MQTT_PUB_TOPIC_MAX])
{
	char	path[DEVICE_MQTT_PATH_MAX];

	device_mqtt_path(dev->mqtt_prefix, point->mqtt_topic, path);
	return (u32)snprintf(out, MQTT_PUB_TOPIC_MAX, "%s/%s", pub->root, path);
}

/** @brief Builds a PUBLISH frame; false when it does not fit (a topic that is too long). */
static bool
mt_publish_frame(const mqtt_publisher_t* pub, const watch_event_t* event,
		 u8 frame[MQTT_PUB_FRAME_MAX], u32* frame_len)
{
	char	topic[MQTT_PUB_TOPIC_MAX];
	char	payload[MQTT_PUB_FRAME_MAX];
	u32	topic_len = mt_full_topic(pub, event->dev, event->point, topic);
	u32	payload_len = mqtt_event_payload(event, payload, sizeof(payload));
	u32	len = 0;

	if (5 + 2 + topic_len + payload_len > MQTT_PUB_FRAME_MAX)
		return false;
	frame[len++] = (u8)(MT_PUBLISH | (pub->options.retain ? 1 : 0));
	len += mqtt_varint(2 + topic_len + payload_len, frame + len);
	mqtt_string(frame, &len, topic, topic_len);
	memcpy(frame + len, payload, payload_len);
	*frame_len = len + payload_len;
	return true;
}

static void	mt_violation(mqtt_publisher_t* pub, const char* what);

/** @brief Whether another publish may wait for an acknowledgement (held ones have their place already). */
static bool
mt_window_open(const mqtt_publisher_t* pub)
{
	return pub->options.qos == 0 ||
	       pub->inflight_count + pub->held < MQTT_PUB_INFLIGHT;
}

/** @brief Queues a built publish, with its packet id when its QoS asks for one; false when the medium does not take it. */
static bool
mt_send_publish(mqtt_publisher_t* pub, u8* frame, u32 len, u64 now_ms)
{
	u8	qos = (frame[0] >> 1) & 3;
	u16	id = 0;

	if (qos > 0)
	{
		/* Ids go round through 65535 while at most MQTT_PUB_INFLIGHT are held: none repeats. */
		pub->last_id = (u16)(pub->last_id == 0xFFFF ? 1 : pub->last_id + 1);
		id           = pub->last_id;
		mqtt_publish_set_id(frame, len, id);
	}
	if (!net_tcp_out_send(&pub->out, frame, len))
		return false;
	pub->published++;
	pub->ping_at_ms = now_ms + (u64)MQTT_PUB_KEEPALIVE_S * 1000;
	if (qos > 0 &&
	    pub->inflight_count < MQTT_PUB_INFLIGHT)
	{
		pub->inflight[pub->inflight_count].id         = id;
		pub->inflight[pub->inflight_count].await      = qos == 1 ? MQTT_PUBACK : MQTT_PUBREC;
		pub->inflight[pub->inflight_count].expires_ms = now_ms + (u64)MQTT_PUB_ACK_S * 1000;
		pub->inflight_count++;
	}
	return true;
}

/** @brief The broker's PUBACK, PUBREC or PUBCOMP; one that answers nothing is ignored. */
static void
mt_ack(mqtt_publisher_t* pub, u8 first, const u8* body, u32 len, u64 now_ms)
{
	u8	type = first & 0xF0;
	u16	id = 0;
	u8	frame[4];

	if (!mqtt_parse_ack(first, type, body, len, &id))
	{
		mt_violation(pub, "the broker sent a malformed acknowledgement");
		return;
	}
	for (u32 i = 0; i < pub->inflight_count; i++)
	{
		if (pub->inflight[i].id != id ||
		    pub->inflight[i].await != type)
			continue;
		if (type == MQTT_PUBREC)
		{
			pub->inflight[i].await      = MQTT_PUBCOMP;
			pub->inflight[i].expires_ms = now_ms + (u64)MQTT_PUB_ACK_S * 1000;
		}
		else
			pub->inflight[i] = pub->inflight[--pub->inflight_count];
		break;
	}
	if (type == MQTT_PUBREC)
		(void)net_tcp_out_send(&pub->out, frame, mqtt_puback_frame(frame, sizeof(frame), MQTT_PUBREL, id));
}

/** @brief Frees the places of the publishes that were not acknowledged in time. */
static void
mt_expire(mqtt_publisher_t* pub, u64 now_ms)
{
	for (u32 i = pub->inflight_count; i > 0; i--)
	{
		if (pub->inflight[i - 1].expires_ms > now_ms)
			continue;
		LOG_DEBUG("mqtt: publish %u was not acknowledged", pub->inflight[i - 1].id);
		pub->inflight[i - 1] = pub->inflight[--pub->inflight_count];
	}
}

/**
 * @brief One changed point: decides the device faults and queues the publish (or suppresses it).
 *
 * False when the medium's queue (or the hold of delayed publishes) has no room for the frame:
 * nothing was decided, and the watch keeps the point changed so a later poll publishes it.
 */
static bool
mt_publish_one(mqtt_publisher_t* pub, const watch_event_t* event, u64 now_ms)
{
	fault_set_t	faults = device_effective_faults(event->dev);
	fault_decision_t	decision;
	u8	frame[MQTT_PUB_FRAME_MAX];
	u32	len = 0;

	if (!event->point->mqtt_topic ||
	    !event->dev->mqtt_prefix[0])
		return true;
	if (!mt_publish_frame(pub, event, frame, &len) ||
	    (len = mqtt_publish_set_qos(frame, len, sizeof(frame), pub->options.qos, 0)) == 0)
	{
		LOG_WARN("mqtt: topic of %s %u does not fit one publish",
			 space_name(event->point->space), event->point->address);
		pub->dropped_full++;
		return true;
	}
	if (!mt_window_open(pub) ||
	    !net_tcp_out_fits(&pub->out, len) ||
	    pub->held >= MQTT_PUB_HELD_MAX ||
	    pub->held_bytes + len > MQTT_PUB_HELD_BYTES)
	{
		pub->backlog = true;
		return false;
	}
	decision = fault_decide_at(&faults, &pub->rng, &event->dev->fault_runtime,
				   now_ms, event->dev->start_ms);
	if (decision.exception_code != 0 ||
	    decision.drop ||
	    decision.sensor_disconnect)
	{
		pub->dropped_fault++;
		return true;
	}
	if (decision.corrupt != FAULT_CORRUPT_NONE &&
	    len > 0)
		frame[len - 1] ^= 0xFF;
	if (decision.delay_ms > 0)
	{
		/* Every held publish keeps its own frame and due time. */
		memcpy(pub->held_tx + pub->held_bytes, frame, len);
		pub->held_due_ms[pub->held] = now_ms + decision.delay_ms;
		pub->held_len[pub->held]    = len;
		pub->held++;
		pub->held_bytes += len;
	}
	else
		(void)mt_send_publish(pub, frame, len, now_ms);
	if (decision.restart)
		device_restart(event->dev, now_ms);
	return true;
}

/** @brief Queues the held publishes whose delay is over, in decision order, while the medium takes them. */
static void
mt_release_held(mqtt_publisher_t* pub, u64 now_ms)
{
	u32	i = 0;
	u32	at = 0;

	while (i < pub->held)
	{
		u32	len = pub->held_len[i];

		if (pub->held_due_ms[i] > now_ms)
		{
			at += len;
			i++;
			continue;
		}
		if (!mt_send_publish(pub, pub->held_tx + at, len, now_ms))
			return;		/* the queue is full: the rest waits for it to drain */
		memmove(pub->held_tx + at, pub->held_tx + at + len, pub->held_bytes - at - len);
		memmove(pub->held_due_ms + i, pub->held_due_ms + i + 1, (pub->held - i - 1) * sizeof(pub->held_due_ms[0]));
		memmove(pub->held_len + i, pub->held_len + i + 1, (pub->held - i - 1) * sizeof(pub->held_len[0]));
		pub->held--;
		pub->held_bytes -= len;
	}
}

/** @brief The earliest due time of the held publishes; 0 when none is held. */
static u64
mt_held_due(const mqtt_publisher_t* pub)
{
	u64	due = 0;

	for (u32 i = 0; i < pub->held; i++)
	{
		if (due == 0 ||
		    pub->held_due_ms[i] < due)
			due = pub->held_due_ms[i];
	}
	return due;
}

/** @brief watch_poll callback: one call per changed point; false leaves it for a later poll. */
static bool
mt_on_change(void* user, const watch_event_t* event)
{
	return mt_publish_one((mqtt_publisher_t*)user, event, os_now_ms());
}

/**
 * @brief Creates the watch on the first tick that has devices (config reads remotes first), and
 *        builds it again when a device or a point was added since, keeping what the old one
 *        reported, so late points are published too. The two arenas take turns: the new watch is
 *        built in the free one, then the old one is dropped.
 */
static void
mt_ensure_watch(mqtt_publisher_t* pub)
{
	device_t* const*	devices = pub->options.devices;
	u32			count = pub->options.device_count ? *pub->options.device_count : 0;
	u32			side = pub->watch ? 1 - pub->watch_side : 0;
	watch_t*		watch;

	if (count == 0 ||
	    (pub->watch &&
	     watch_covers(pub->watch, devices, count)))
		return;
	if (!pub->watch_arena[side])
		pub->watch_arena[side] = ARENA_ALLOC();
	if (!pub->watch_arena[side])
	{
		LOG_WARN("mqtt: out of memory while watching the devices");
		return;
	}
	arena_clear(pub->watch_arena[side]);
	watch = watch_new(pub->watch_arena[side], devices, count);
	if (!watch)
	{
		LOG_WARN("mqtt: out of memory while watching the devices");
		return;
	}
	if (pub->watch)
		watch_carry(watch, pub->watch);
	pub->watch      = watch;
	pub->watch_side = side;
	for (u32 d = 0; d < count; d++)
	{
		if (devices[d]->mqtt_prefix[0])
			continue;
		for (u32 i = 0; i < devices[d]->point_count; i++)
		{
			if (!devices[d]->points[i].mqtt_topic)
				continue;
			LOG_WARN("mqtt: device '%s' has points with an mqtt topic but no mqtt prefix; they are not published",
				 devices[d]->name);
			break;
		}
	}
}

/** @brief Sends the CONNECT (clean session, the client id, the credentials, keep-alive). */
static void
mt_send_connect(mqtt_publisher_t* pub)
{
	u8	frame[MQTT_CONNECT_MAX];
	u32	len = mqtt_connect_frame(frame, sizeof(frame), pub->client_id, pub->username, pub->password,
					 MQTT_PUB_KEEPALIVE_S, pub->will_topic, pub->will_message,
					 pub->options.will_retain);

	if (len > 0 &&
	    net_tcp_out_send(&pub->out, frame, len))
		pub->ping_at_ms = os_now_ms() + (u64)MQTT_PUB_KEEPALIVE_S * 1000;
}

/** @brief The adapter met a protocol violation: the medium drops the connection. */
static void
mt_violation(mqtt_publisher_t* pub, const char* what)
{
	LOG_WARN("mqtt: %s; dropping the connection", what);
	pub->close_req = true;
}

/** @brief Subscribes to everything below the root; only the `/set` topics are used. */
static void
mt_subscribe(mqtt_publisher_t* pub)
{
	char	filter[MQTT_PUB_ROOT_MAX + 3];
	u8	frame[MQTT_PUB_FRAME_MAX];
	u32	len;

	snprintf(filter, sizeof(filter), "%s/#", pub->root);
	len = mqtt_subscribe_frame(frame, sizeof(frame), 1, filter, false);
	if (len == 0 ||
	    !net_tcp_out_send(&pub->out, frame, len))
		LOG_WARN("mqtt: cannot subscribe to '%s'", filter);
}

/** @brief Appends a PUBLISH to the queue of requests; false when it has no room. */
static bool
mt_queue_publish(mqtt_publisher_t* pub, const char* topic, const u8* payload, u32 len, bool retain)
{
	u8	frame[MQTT_PUB_FRAME_MAX];
	u32	n = mqtt_publish_frame(frame, sizeof(frame), topic, payload, len, retain);

	if (n > 0)
		n = mqtt_publish_set_qos(frame, n, sizeof(frame), pub->options.qos, 0);
	if (n == 0 ||
	    n > sizeof(pub->commands) - pub->command_len)
		return false;
	memcpy(pub->commands + pub->command_len, frame, n);
	pub->command_len += n;
	return true;
}

/** @brief Calls the function at `<root>/<path>` and queues its reply at `<root>/<path>/response`; false when
 *         `path` is no function. */
static bool
mt_call(mqtt_publisher_t* pub, const char* path, u32 path_len, const mqtt_publish_t* p, u64 now_ms)
{
	fault_decision_t	decision = { 0 };
	device_t*		dev = NULL;
	u8			reply[DEVICE_FUNCTION_REPLY_MAX];
	int			reply_len = -1;
	char			topic[MQTT_PUB_TOPIC_MAX + 10];

	if (!mqtt_call_function(pub->options.devices, *pub->options.device_count, &pub->rng, path, path_len,
				p->payload, p->payload_len, now_ms, &dev, &decision, reply, sizeof(reply),
				&reply_len))
		return false;
	if (reply_len >= 0)
	{
		snprintf(topic, sizeof(topic), "%s/%.*s/response", pub->root, (int)path_len, path);
		if (!mt_queue_publish(pub, topic, reply, (u32)reply_len, false))
			LOG_WARN("mqtt: no room for the reply at %s", topic);
	}
	if (decision.restart &&
	    dev)
		device_restart(dev, now_ms);
	return true;
}

/** @brief A message of the broker: `<root>/<prefix>/<topic>/set` writes the point, `<root>/<prefix>/<topic>`
 *         of a function calls it, anything else is ignored. */
static void
mt_command(mqtt_publisher_t* pub, u8 first, const u8* body, u32 len, u64 now_ms)
{
	mqtt_publish_t		p;
	fault_decision_t	decision = { 0 };
	device_t*		dev = NULL;
	mqtt_write_result_t	result;
	size_t			root_len = strlen(pub->root);
	const char*		path;
	u32			path_len;

	if (!mqtt_parse_publish(first, body, len, &p))
	{
		mt_violation(pub, "the broker sent a malformed PUBLISH");
		return;
	}
	/* A retained command would run again after every reconnect. */
	if (p.retain ||
	    p.topic_len <= root_len + 1 ||
	    memcmp(p.topic, pub->root, root_len) != 0 ||
	    p.topic[root_len] != '/')
		return;
	path     = (const char*)p.topic + root_len + 1;
	path_len = (u32)(p.topic_len - root_len - 1);
	/* The topic of a point carries the values elk itself publishes: it calls nothing. */
	if (!mqtt_topic_is_point(pub->options.devices, *pub->options.device_count, path, path_len) &&
	    mt_call(pub, path, path_len, &p, now_ms))
		return;
	if (path_len <= 4 ||
	    memcmp(path + path_len - 4, "/set", 4) != 0)
		return;
	result = mqtt_write_point(pub->options.devices, *pub->options.device_count, &pub->rng, path, path_len - 4,
				  p.payload, p.payload_len, now_ms, &dev, &decision);
	if (result != MQTT_WRITE_OK)
		LOG_DEBUG("mqtt: command %.*s not written (%s)", (int)p.topic_len, (const char*)p.topic,
			  mqtt_write_result_name(result));
	if (decision.restart &&
	    dev)
		device_restart(dev, now_ms);
}

/** @brief Keeps the payload of a message for the reads that follow its topic. */
static void
mt_store_value(mqtt_publisher_t* pub, u8 first, const u8* body, u32 len)
{
	mqtt_publish_t	p;

	if (!mqtt_parse_publish(first, body, len, &p) ||
	    p.payload_len > MQTT_PUB_VALUE_MAX)
		return;
	for (u32 i = 0; i < pub->read_count; i++)
	{
		mqtt_pub_read_t*	r = &pub->reads[i];

		if (strlen(r->topic) != p.topic_len ||
		    memcmp(r->topic, p.topic, p.topic_len) != 0)
			continue;
		memcpy(r->value, p.payload, p.payload_len);
		r->len  = p.payload_len;
		r->have = true;
	}
}

/** @brief Subscribes to the topics of new reads and sends the queued writes, as far as the medium takes them. */
static void
mt_send_requests(mqtt_publisher_t* pub, u64 now_ms)
{
	for (u32 i = 0; i < pub->read_count; i++)
	{
		u8	frame[MQTT_TOPIC_MAX + 16];
		u32	len;

		if (pub->reads[i].subscribed)
			continue;
		len = mqtt_subscribe_frame(frame, sizeof(frame), (u16)(i + 2), pub->reads[i].topic, false);
		if (!net_tcp_out_send(&pub->out, frame, len))
			return;
		pub->reads[i].subscribed = true;
	}
	while (pub->command_len > 0)
	{
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;
		u8		frame[MQTT_PUB_FRAME_MAX];

		if (mqtt_packet_split(pub->commands, pub->command_len, &first, &body, &body_len, &used) != 1 ||
		    used > sizeof(frame))
		{
			pub->command_len = 0;
			return;
		}
		memcpy(frame, pub->commands, used);
		if (((first & 0x06) != 0 && !mt_window_open(pub)) ||
		    !net_tcp_out_fits(&pub->out, used) ||
		    !mt_send_publish(pub, frame, used, now_ms))
			return;
		memmove(pub->commands, pub->commands + used, pub->command_len - used);
		pub->command_len -= used;
	}
}

bool
mqtt_publisher_write(mqtt_publisher_t* pub, const char* topic, const u8* payload, u32 len)
{
	return mt_queue_publish(pub, topic, payload, len, pub->options.retain);
}

bool
mqtt_publisher_read(mqtt_publisher_t* pub, const char* topic, const remote_dest_t* dest, bool bit)
{
	mqtt_pub_read_t*	r = NULL;
	u32			at;

	for (u32 i = 0; i < pub->read_count; i++)
	{
		if (strcmp(pub->reads[i].topic, topic) == 0)
			r = &pub->reads[i];
	}
	if (!r)
	{
		if (pub->read_count == MQTT_PUB_READS)
			return false;
		r = &pub->reads[pub->read_count++];
		memset(r, 0, sizeof(*r));
		snprintf(r->topic, sizeof(r->topic), "%s", topic);
	}
	/* A read that repeats before its value came waits once. */
	for (at = 0; at < r->waiting; at++)
	{
		if (r->dest[at].dev == dest->dev &&
		    r->dest[at].var == dest->var &&
		    r->dest[at].space == dest->space &&
		    r->dest[at].address == dest->address)
			break;
	}
	if (at == MQTT_PUB_WAITING)
		return false;
	r->dest[at] = *dest;
	r->bit[at]  = bit;
	r->waiting += at == r->waiting ? 1 : 0;
	return true;
}

bool
mqtt_publisher_next_value(mqtt_publisher_t* pub, remote_dest_t* dest, val_t* value)
{
	for (u32 i = 0; i < pub->read_count; i++)
	{
		mqtt_pub_read_t*	r = &pub->reads[i];

		while (r->have &&
		       r->waiting > 0)
		{
			u32		at = --r->waiting;
			elk_value_t	v = { 0 };
			const char*	why = mqtt_payload_parse(r->bit[at] ? ELK_TYPE_BOOL : ELK_TYPE_F64,
								 r->value, r->len, &v);

			if (why)
			{
				LOG_DEBUG("mqtt: the payload of '%s' %s", r->topic, why);
				continue;
			}
			*dest  = r->dest[at];
			*value = r->bit[at] ? (val_t){ .type = VAL_BOOL, .b = v.value.as_bool } :
					      (val_t){ .type = VAL_NUM, .n = v.value.as_f64 };
			return true;
		}
	}
	return false;
}

void
mqtt_publisher_forget_device(mqtt_publisher_t* pub, const device_t* dev)
{
	for (u32 i = 0; i < pub->read_count; i++)
	{
		mqtt_pub_read_t*	r = &pub->reads[i];
		u32			kept = 0;

		for (u32 k = 0; k < r->waiting; k++)
		{
			if (r->dest[k].dev == dev)
				continue;
			r->dest[kept]  = r->dest[k];
			r->bit[kept++] = r->bit[k];
		}
		r->waiting = kept;
	}
}

/** @brief Pops one complete MQTT packet out of the receive buffer and handles it. */
static void
mt_dispatch(mqtt_publisher_t* pub, u64 now_ms)
{
	while (pub->rx_len >= 2)
	{
		u32		len = 0;
		u32		mult = 1;
		u32		vint_len = 0;
		u32		i = 1;

		/* The remaining-length varint may still be incomplete: wait for it. */
		for (;;)
		{
			if (i >= pub->rx_len)
				return;
			len += (u32)(pub->rx[i] & 0x7F) * mult;
			vint_len++;
			i++;
			if (!(pub->rx[i - 1] & 0x80))
				break;
			if (vint_len == 4)
			{
				mt_violation(pub, "the broker sent a malformed remaining length");
				return;
			}
			mult *= 128;
		}
		if (1 + vint_len + len > MQTT_PUB_RX_MAX &&
		    (pub->rx[0] & 0xF0) == MQTT_PUBLISH)
		{
			/* Too long to hold, so it is no command for a point: drop it as it arrives. */
			pub->rx_skip = 1 + vint_len + len - pub->rx_len;
			pub->rx_len  = 0;
			return;
		}
		if (1 + vint_len + len > pub->rx_len)
			return;		/* wait for the rest of the packet */
		switch (pub->rx[0] & 0xF0)
		{
		case MT_CONNACK:
		{
			if (len < 2 ||
			    1 + vint_len + 2 > pub->rx_len)
			{
				mt_violation(pub, "the broker sent a short CONNACK");
				return;
			}
			u8	rc = pub->rx[1 + vint_len + 1];

			if (rc != 0)
			{
				LOG_WARN("mqtt: the broker refused the connection (return code %u: %s)", rc, mqtt_connack_text(rc));
				pub->close_req = true;
				return;
			}
			if (!pub->session_up)
				LOG_INFO("mqtt: the broker accepted the connection");
			pub->session_up = true;
			if (pub->options.subscribe)
				mt_subscribe(pub);
			mt_ensure_watch(pub);
			if (pub->watch)
				watch_mark_all_changed(pub->watch);
		} break;
		case MQTT_PUBLISH:
		{
			if (!pub->options.subscribe &&
			    pub->read_count == 0)
			{
				mt_violation(pub, "the broker sent a message to a publisher that did not subscribe");
				return;
			}
			mt_store_value(pub, pub->rx[0], pub->rx + 1 + vint_len, len);
			if (pub->options.subscribe)
				mt_command(pub, pub->rx[0], pub->rx + 1 + vint_len, len, now_ms);
		} break;
		case MQTT_PUBACK:
		case MQTT_PUBREC:
		case MQTT_PUBCOMP:
		{
			mt_ack(pub, pub->rx[0], pub->rx + 1 + vint_len, len, now_ms);
		} break;
		case MQTT_SUBACK:
		{
			if (len >= 3 &&
			    pub->rx[1 + vint_len + 2] == 0x80)
				LOG_WARN("mqtt: the broker refused the subscription");
		} break;
		case MT_PINGRESP:
		{
			pub->awaiting_pong = false;
		} break;
		default:
		{
			mt_violation(pub, "the broker sent an unexpected packet");
			return;
		}
		}
		u32 used = 1 + vint_len + len;

		memmove(pub->rx, pub->rx + used, pub->rx_len - used);
		pub->rx_len -= used;
	}
}

static void
mt_feed(void* actx, const u8* data, u32 n, u64 now_ms)
{
	mqtt_publisher_t* pub = actx;

	while (n > 0 &&
	       !pub->close_req)
	{
		u32	take;

		if (pub->rx_skip > 0)
		{
			take          = MIN(n, pub->rx_skip);
			pub->rx_skip -= take;
			data         += take;
			n            -= take;
			continue;
		}
		take = MIN(n, (u32)MQTT_PUB_RX_MAX - pub->rx_len);
		if (take == 0)
		{
			mt_violation(pub, "the broker sent a packet that does not fit the receive buffer");
			return;
		}
		memcpy(pub->rx + pub->rx_len, data, take);
		pub->rx_len += take;
		data        += take;
		n           -= take;
		mt_dispatch(pub, now_ms);
	}
}

static void
mt_connected(void* actx, u64 now_ms)
{
	mqtt_publisher_t* pub = actx;

	pub->session_up   = false;
	pub->connack_deadline_ms = now_ms + (u64)MQTT_PUB_CONNACK_TIMEOUT_S * 1000;
	pub->close_req    = false;
	pub->rx_len       = 0;
	pub->rx_skip       = 0;
	pub->awaiting_pong = false;
	pub->held         = 0;
	pub->held_bytes   = 0;
	pub->backlog      = false;
	pub->inflight_count = 0;
	/* The new connection subscribes again, and what was read before may have changed since. */
	for (u32 i = 0; i < pub->read_count; i++)
		pub->reads[i].subscribed = pub->reads[i].have = false;
	mt_send_connect(pub);
}

static void
mt_disconnected(void* actx, net_close_reason_t reason, u64 now_ms)
{
	mqtt_publisher_t* pub = actx;

	(void)reason;
	(void)now_ms;
	pub->session_up    = false;
	pub->close_req     = false;
	pub->rx_len        = 0;
	pub->rx_skip       = 0;
	pub->awaiting_pong = false;
	pub->held          = 0;
	pub->held_bytes    = 0;
	pub->backlog       = false;
	pub->inflight_count = 0;
	/* The new connection subscribes again, and what was read before may have changed since. */
	for (u32 i = 0; i < pub->read_count; i++)
		pub->reads[i].subscribed = pub->reads[i].have = false;
}

static u64
mt_deadline(void* actx, u64 now_ms)
{
	mqtt_publisher_t* pub = actx;
	u64	deadline = 0;
	u64	held_due = mt_held_due(pub);
	bool	drained = net_tcp_out_pending(&pub->out) == 0;

	if (!pub->session_up)
		return pub->connack_deadline_ms;
	/* Changes the queue could not take: poll again as soon as it drained (until then the medium
	 * waits for the socket to take the queued bytes). A full hold drains at its due times. */
	if (pub->backlog &&
	    drained &&
	    mt_window_open(pub) &&
	    pub->held < MQTT_PUB_HELD_MAX)
		return now_ms;
	/* A remote write or a new read topic is waiting and the medium can take it. */
	if (drained)
	{
		if (pub->command_len > 0 &&
		    mt_window_open(pub))
			return now_ms;
		for (u32 i = 0; i < pub->read_count; i++)
		{
			if (!pub->reads[i].subscribed)
				return now_ms;
		}
	}
	/* A held publish wakes the step when it is due (a due one that waits for room in the queue
	 * is released by the step the socket wakes). */
	if (held_due != 0 &&
	    (held_due > now_ms || drained))
		deadline = held_due;
	for (u32 i = 0; !mt_window_open(pub) && i < pub->inflight_count; i++)
	{
		if (deadline == 0 ||
		    pub->inflight[i].expires_ms < deadline)
			deadline = pub->inflight[i].expires_ms;	/* a full window opens again then */
	}
	if (pub->awaiting_pong &&
	    (deadline == 0 || pub->pong_deadline_ms < deadline))
		deadline = pub->pong_deadline_ms;
	if (pub->ping_at_ms != 0 &&
	    (deadline == 0 || pub->ping_at_ms < deadline))
		deadline = pub->ping_at_ms;
	if (deadline != 0 &&
	    deadline <= now_ms)
		deadline = now_ms;
	return deadline;
}

static void
mt_tick(void* actx, u64 now_ms)
{
	mqtt_publisher_t* pub = actx;

	if (pub->close_req)
		return;
	mt_ensure_watch(pub);
	if (!pub->session_up)
	{
		if (now_ms >= pub->connack_deadline_ms)
			mt_violation(pub, "the broker did not answer CONNECT");
		return;
	}
	mt_expire(pub, now_ms);
	mt_release_held(pub, now_ms);
	mt_send_requests(pub, now_ms);
	if (pub->awaiting_pong &&
	    now_ms >= pub->pong_deadline_ms)
	{
		mt_violation(pub, "the broker did not answer the ping");
		return;
	}
	if (pub->watch)
	{
		pub->backlog = false;
		watch_poll(pub->watch, now_ms, mt_on_change, pub);
	}
	if (pub->ping_at_ms == 0 ||
	    now_ms >= pub->ping_at_ms)
	{
		u8	ping[2] = { MT_PINGREQ, 0 };

		if (net_tcp_out_send(&pub->out, ping, 2))
		{
			pub->awaiting_pong    = true;
			pub->pong_deadline_ms = now_ms + (u64)MQTT_PUB_PONG_TIMEOUT_S * 1000;
			pub->ping_at_ms       = now_ms + (u64)MQTT_PUB_KEEPALIVE_S * 1000;
		}
	}
}

static bool
mt_close_requested(void* actx)
{
	return ((mqtt_publisher_t*)actx)->close_req;
}

static const net_out_proto_t MQTT_PUB_PROTO = {
	.name		= "mqtt",
	.connected	= mt_connected,
	.feed		= mt_feed,
	.disconnected	= mt_disconnected,
	.deadline	= mt_deadline,
	.tick		= mt_tick,
	.close_requested = mt_close_requested,
};

bool
mqtt_publisher_init(mqtt_publisher_t* pub,
		    const mqtt_publisher_options_t* options,
		    const char* host, u16 port, const char* client_id)
{
	net_tcp_out_options_t	medium = { 0 };
	net_tls_client_config_t	tls    = { 0 };

	memset(pub, 0, sizeof(*pub));
	pub->options = *options;
	pub->options.tls = NULL;	/* borrowed for this call only */
	rng_seed(&pub->rng, options->seed);
	snprintf(pub->client_id, sizeof(pub->client_id), "%s", client_id);
	if (options->username)
		snprintf(pub->username, sizeof(pub->username), "%s", options->username);
	if (options->password)
		snprintf(pub->password, sizeof(pub->password), "%s", options->password);
	if (options->will_topic)
		snprintf(pub->will_topic, sizeof(pub->will_topic), "%s", options->will_topic);
	if (options->will_message)
		snprintf(pub->will_message, sizeof(pub->will_message), "%s", options->will_message);
	snprintf(pub->root, sizeof(pub->root), "%s:%u", host, (u32)port);
	if (options->tls &&
	    options->tls->enabled)
	{
		tls = (net_tls_client_config_t){ .ca_certificate = options->tls->ca_certificate,
						 .certificate    = options->tls->certificate,
						 .private_key    = options->tls->private_key,
						 .verify         = !options->tls->insecure };
		medium.tls      = &tls;
		medium.tls_name = options->tls->server_name;
	}
	return net_tcp_out_init(&pub->out, &MQTT_PUB_PROTO, pub, host, port, &medium, options->obs);
}

void
mqtt_publisher_close(mqtt_publisher_t* pub)
{
	net_tcp_out_close(&pub->out);
	pub->watch = NULL;
	for (u32 i = 0; i < 2; i++)
	{
		if (pub->watch_arena[i])
			arena_release(pub->watch_arena[i]);
		pub->watch_arena[i] = NULL;
	}
}

bool
mqtt_publisher_up(const mqtt_publisher_t* pub)
{
	return pub->session_up;
}

bool
mqtt_publisher_ever_connected(const mqtt_publisher_t* pub)
{
	return pub->session_up || pub->rx_len > 0 || pub->out.state == NET_OUT_UP;
}

bool
mqtt_publisher_link_up(const mqtt_publisher_t* pub)
{
	return pub->out.state != NET_OUT_DOWN;
}
