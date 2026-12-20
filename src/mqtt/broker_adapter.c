/**
 * @file
 * @brief The MQTT 3.1.1 broker adapter of the TCP stream medium; see broker_adapter.h.
 */
#define _GNU_SOURCE
#include "mqtt/broker_adapter.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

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

/* Queues a built packet behind the others; a client that leaves too many unread is closed. */
static bool
queue(mqtt_broker_adapter_t* broker, net_conn_t* nc, const u8* frame, u32 len)
{
	mqtt_session_t*	s = session_of(nc);

	if (len == 0 ||
	    s->tx_len + len > MQTT_BROKER_CTRL_MAX)
	{
		violation(broker, nc, "does not read its packets");
		return false;
	}
	memcpy(s->tx + s->tx_len, frame, len);
	s->tx_len += len;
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
	if (queue(broker, nc, frame, mqtt_connack_frame(frame, sizeof(frame), false, code)))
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
	if (!queue(broker, nc, frame, mqtt_connack_frame(frame, sizeof(frame), false, 0)))
		return;
	s->up          = true;
	s->keepalive_ms = (u64)c.keepalive_s * 1500;
	s->last_rx_ms  = now_ms;
	broker->connects++;
	LOG_DEBUG("mqtt client %s connected as '%s' (keep-alive %us)", nc->peer ? nc->peer : "?", s->client_id,
		  c.keepalive_s);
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
		bool	have = false;

		codes[n] = 0x80;
		if (mqtt_filter_ok((const char*)f.filter, f.filter_len))
		{
			for (u32 i = 0; i < s->filter_count; i++)
				have = have ||
				       (strlen(s->filters[i]) == f.filter_len &&
					memcmp(s->filters[i], f.filter, f.filter_len) == 0);
			if (!have &&
			    s->filter_count < MQTT_BROKER_FILTERS)
			{
				memcpy(s->filters[s->filter_count], f.filter, f.filter_len);
				s->filters[s->filter_count][f.filter_len] = '\0';
				s->filter_count++;
				have = true;
			}
			if (have)
				codes[n] = 0;	/* QoS 0 is granted whatever was asked */
		}
		n++;
	}
	(void)queue(broker, nc, frame, mqtt_suback_frame(frame, sizeof(frame), sub.packet_id, codes, n));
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
	(void)queue(broker, nc, frame, mqtt_unsuback_frame(frame, sizeof(frame), sub.packet_id));
}

static void
handle_publish(mqtt_broker_adapter_t* broker, net_conn_t* nc, u8 first, const u8* body, u32 len)
{
	mqtt_publish_t	p;
	u8		frame[4];

	if (!mqtt_parse_publish(first, body, len, &p))
	{
		violation(broker, nc, "sent a malformed PUBLISH");
		return;
	}
	if (p.qos == 2)
	{
		violation(broker, nc, "published at QoS 2, which this broker does not take");
		return;
	}
	broker->publishes_in++;
	if (p.qos == 1)
		(void)queue(broker, nc, frame, mqtt_puback_frame(frame, sizeof(frame), MQTT_PUBACK, p.packet_id));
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
			handle_publish(broker, nc, first, body, len);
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
				(void)queue(broker, nc, frame, mqtt_pingresp_frame(frame, sizeof(frame)));
		} break;
		case MQTT_DISCONNECT:
		{
			if (first != MQTT_DISCONNECT ||
			    len != 0)
				violation(broker, nc, "sent a malformed DISCONNECT");
			else
			{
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
		handle_packet(broker, nc, first, body, body_len, now_ms);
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

static void
broker_close(void* actx, net_conn_t* conn)
{
	(void)actx;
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
	(void)now_ms;
	return session_expiry(actx, session_of(conn));
}

static void
broker_tick(void* actx, net_conn_t* conn, u64 now_ms, u64 now_us)
{
	mqtt_session_t*	s = session_of(conn);
	u64		at = session_expiry(actx, s);

	(void)now_us;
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

/* The first packet of the queue, as the medium writes it. */
static bool
broker_reply(void* actx, net_conn_t* conn, net_reply_t* out)
{
	mqtt_session_t*	s = session_of(conn);
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u8		first = 0;

	(void)actx;
	if (s->tx_len == 0 ||
	    mqtt_packet_split(s->tx, s->tx_len, &first, &body, &body_len, &used) != 1)
		return false;
	*out = (net_reply_t){ .buf = s->tx, .len = used, .sent = s->tx_sent, .due_ms = 0 };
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
	return true;
}
