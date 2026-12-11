/**
 * @file
 * @brief MQTT 3.1.1 publisher: the net_out_proto_t adapter that publishes changed points to a
 *        broker (see mqtt/mqtt.h).
 */
#include "mqtt/mqtt.h"
#include "device/fault.h"
#include "device/machine.h"
#include "os/os_time.h"
#include "util/log.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief MQTT control packet types (the high nibble of the fixed header). */
enum
{
	MT_CONNECT	= 0x10,
	MT_CONNACK	= 0x20,
	MT_PUBLISH	= 0x30,
	MT_PINGREQ	= 0xC0,
	MT_PINGRESP	= 0xD0,
};

/** @brief Writes @p len as an MQTT remaining-length varint at @p out; returns the bytes written. */
static u32
mt_varint(u32 len, u8 out[4])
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

/** @brief Appends an MQTT UTF-8 string (2-byte length and the bytes) to @p frame. */
static void
mt_string(u8* frame, u32* len, const char* text, u32 n)
{
	frame[(*len)++] = (u8)(n >> 8);
	frame[(*len)++] = (u8)n;
	memcpy(frame + *len, text, n);
	*len += n;
}

/** @brief The full topic of a point: the broker root, then the device prefix and point topic. */
static u32
mt_full_topic(const mqtt_publisher_t* pub, const device_t* dev, const point_t* point,
	      char out[MQTT_PUB_TOPIC_MAX])
{
	char	path[DEVICE_MQTT_PATH_MAX];

	device_mqtt_path(dev->mqtt_prefix, point->mqtt_topic, path);
	return (u32)snprintf(out, MQTT_PUB_TOPIC_MAX, "%s/%s", pub->root, path);
}

/** @brief Writes the shortest text that parses back to the same value (through float for an
 *         f32 point, through double for an f64 one). */
static void
mt_float_text(char* out, u32 cap, f64 value, bool as_float32)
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

/** @brief The payload text of a watch event; returns its length. */
static u32
mt_payload(const watch_event_t* event, char out[MQTT_PUB_FRAME_MAX])
{
	switch (event->kind)
	{
	case WATCH_BOOL:
	{
		strcpy(out, event->b ? "true" : "false");
	} break;
	case WATCH_INT:
	{
		snprintf(out, MQTT_PUB_FRAME_MAX, "%" PRId64, event->i);
	} break;
	case WATCH_UINT:
	{
		snprintf(out, MQTT_PUB_FRAME_MAX, "%" PRIu64, event->u);
	} break;
	case WATCH_FLOAT:
	{
		mt_float_text(out, MQTT_PUB_FRAME_MAX, event->f, event->point->type == VT_F32);
	} break;
	default:
	{
		size_t	len = strlen(event->text);

		if (len >= MQTT_PUB_FRAME_MAX)
			len = MQTT_PUB_FRAME_MAX - 1;
		memcpy(out, event->text, len);
		out[len] = '\0';
	} break;
	}
	return (u32)strlen(out);
}

/** @brief Builds a PUBLISH frame; false when it does not fit (a topic that is too long). */
static bool
mt_publish_frame(const mqtt_publisher_t* pub, const watch_event_t* event,
		 u8 frame[MQTT_PUB_FRAME_MAX], u32* frame_len)
{
	char	topic[MQTT_PUB_TOPIC_MAX];
	char	payload[MQTT_PUB_FRAME_MAX];
	u32	topic_len = mt_full_topic(pub, event->dev, event->point, topic);
	u32	payload_len = mt_payload(event, payload);
	u32	len = 0;

	if (5 + 2 + topic_len + payload_len > MQTT_PUB_FRAME_MAX)
		return false;
	frame[len++] = MT_PUBLISH;
	len += mt_varint(2 + topic_len + payload_len, frame + len);
	mt_string(frame, &len, topic, topic_len);
	memcpy(frame + len, payload, payload_len);
	*frame_len = len + payload_len;
	return true;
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
	if (!mt_publish_frame(pub, event, frame, &len))
	{
		LOG_WARN("mqtt: topic of %s %u does not fit one publish",
			 space_name(event->point->space), event->point->address);
		pub->dropped_full++;
		return true;
	}
	if (!net_tcp_out_fits(&pub->out, len) ||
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
	else if (net_tcp_out_send(&pub->out, frame, len))
	{
		pub->published++;
		pub->ping_at_ms = now_ms + (u64)MQTT_PUB_KEEPALIVE_S * 1000;
	}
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
		if (!net_tcp_out_send(&pub->out, pub->held_tx + at, len))
			return;		/* the queue is full: the rest waits for it to drain */
		pub->published++;
		pub->ping_at_ms = now_ms + (u64)MQTT_PUB_KEEPALIVE_S * 1000;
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

/** @brief Sends the CONNECT (clean session, the client id, keep-alive). */
static void
mt_send_connect(mqtt_publisher_t* pub)
{
	u8	frame[MQTT_PUB_FRAME_MAX];
	u32	payload_len = (u32)strlen(pub->client_id);
	u32	rm_len = 10 + 2 + payload_len;	/* variable header plus the client-id string */
	u32	len = 0;

	frame[len++] = MT_CONNECT;
	len += mt_varint(rm_len, frame + len);
	frame[len++] = 0;
	frame[len++] = 4;
	memcpy(frame + len, "MQTT", 4);
	len += 4;
	frame[len++] = 4;		/* protocol level 4: MQTT 3.1.1 */
	frame[len++] = 0x02;		/* clean session */
	frame[len++] = (u8)(MQTT_PUB_KEEPALIVE_S >> 8);
	frame[len++] = (u8)MQTT_PUB_KEEPALIVE_S;
	mt_string(frame, &len, pub->client_id, payload_len);
	if (net_tcp_out_send(&pub->out, frame, len))
		pub->ping_at_ms = os_now_ms() + (u64)MQTT_PUB_KEEPALIVE_S * 1000;
}

/** @brief The adapter met a protocol violation: the medium drops the connection. */
static void
mt_violation(mqtt_publisher_t* pub, const char* what)
{
	LOG_WARN("mqtt: %s; dropping the connection", what);
	pub->close_req = true;
}

/** @brief Pops one complete MQTT packet out of the receive buffer and handles it. */
static void
mt_dispatch(mqtt_publisher_t* pub, u64 now_ms)
{
	(void)now_ms;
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
				LOG_WARN("mqtt: the broker refused the connection (return code %u)", rc);
				pub->close_req = true;
				return;
			}
			if (!pub->session_up)
				LOG_INFO("mqtt: the broker accepted the connection");
			pub->session_up = true;
			mt_ensure_watch(pub);
			if (pub->watch)
				watch_mark_all_changed(pub->watch);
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

	if (pub->rx_len + n > MQTT_PUB_RX_MAX)
	{
		mt_violation(pub, "the broker sent more than one packet of unhandled data");
		return;
	}
	memcpy(pub->rx + pub->rx_len, data, n);
	pub->rx_len += n;
	mt_dispatch(pub, now_ms);
}

static void
mt_connected(void* actx, u64 now_ms)
{
	mqtt_publisher_t* pub = actx;

	pub->session_up   = false;
	pub->connack_deadline_ms = now_ms + (u64)MQTT_PUB_CONNACK_TIMEOUT_S * 1000;
	pub->close_req    = false;
	pub->rx_len       = 0;
	pub->awaiting_pong = false;
	pub->held         = 0;
	pub->held_bytes   = 0;
	pub->backlog      = false;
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
	pub->awaiting_pong = false;
	pub->held          = 0;
	pub->held_bytes    = 0;
	pub->backlog       = false;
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
	    pub->held < MQTT_PUB_HELD_MAX)
		return now_ms;
	/* A held publish wakes the step when it is due (a due one that waits for room in the queue
	 * is released by the step the socket wakes). */
	if (held_due != 0 &&
	    (held_due > now_ms || drained))
		deadline = held_due;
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
	mt_release_held(pub, now_ms);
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
	memset(pub, 0, sizeof(*pub));
	pub->options = *options;
	rng_seed(&pub->rng, options->seed);
	snprintf(pub->client_id, sizeof(pub->client_id), "%s", client_id);
	snprintf(pub->root, sizeof(pub->root), "%s:%u", host, (u32)port);
	return net_tcp_out_init(&pub->out, &MQTT_PUB_PROTO, pub, host, port, NULL, options->obs);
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
