/**
 * @file
 * @brief Modbus client transport: framing, connection handling, deadlines and retries.
 *
 * One request is a small state machine (connect, TLS handshake, send, receive) advanced by
 * client_step() without ever blocking; client_request() is client_begin() plus client_step()
 * until it is done, waiting on client_wait_entry() in between. Stream carriers (TCP, serial)
 * are closed on a timeout so a late reply can never be taken for the next one; datagram
 * carriers drop what arrives before a request is sent.
 */
#include "client/client.h"
#include "client/client_framing.h"
#include "client/client_link.h"
#include "net/net_tls.h"
#include "os/os_time.h"
#include "os/os_wait.h"
#include "util/log.h"
#include "util/mqtt_wire.h"
#include "util/transport.h"
#include "vlib/arena.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/** @brief Defaults and sizes of a client. */
enum
{
	CLIENT_DEFAULT_TIMEOUT_MS = 1000,
	CLIENT_TLS_PORT		  = 802,
	CLIENT_DEFAULT_PORT	  = 1502,
	CLIENT_MQTT_PORT	  = 1883,
	CLIENT_MQTT_TLS_PORT	  = 8883,
	CLIENT_ERROR_MAX	  = 256,
};

/** @brief Where the request in flight is; every state but OP_IDLE is advanced by client_step(). */
enum
{
	OP_IDLE,
	OP_LINK,	/* the link is coming up (see client_link_phase_t) */
	OP_SEND,
	OP_RECV,
};

/**
 * @brief One client: its arena (which holds this struct), settings, descriptor and receive buffer.
 *
 * The tag is the public handle's (`elk_client_t` in include/elk.h), so a handle is a client
 * without a cast.
 */
struct elk_client_t
{
	arena_t*	arena;
	client_options_t o;
	client_link_t	link;		/* the connection: how the bytes travel */
	client_framing_t framing;	/* the Modbus framing: what the bytes mean */
	u8		exception;
	u32		rx_len;
	u8		rx[CLIENT_FRAME_MAX];
	client_mqtt_t	mqtt;		/* XPORT_MQTT */
	char		error[CLIENT_ERROR_MAX];
	/* the request in flight */
	u8		op;
	u8		op_unit;
	bool		op_broadcast;
	bool		op_started;	/* a byte of the reply has arrived */
	u32		op_attempts;	/* attempts left after the current one */
	u32		op_req_len;
	u32		op_frame_len;
	u32		op_sent;
	u64		op_deadline;	/* of the attempt */
	u64		op_last_byte_ms;
	u8		op_req[MODBUS_MAX_PDU];
	u8		op_frame[CLIENT_FRAME_MAX];
};

/* client_new() has no client to own its message, so each thread keeps the last one. */
static _Thread_local char detached_error[CLIENT_ERROR_MAX];

const char*
client_detached_error(void)
{
	return detached_error;
}

void
client_detached_errorf(const char* fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(detached_error, sizeof(detached_error), fmt, ap);
	va_end(ap);
}

const char*
client_error(const client_t* c)
{
	return c ? c->error : "";
}

u8
client_exception(const client_t* c)
{
	return c ? c->exception : 0;
}

void
client_set_error(client_t* c, const char* fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	vsnprintf(c->error, sizeof(c->error), fmt, ap);
	va_end(ap);
}

elk_result_t
client_fail(client_t* c, elk_result_t code, const char* fmt, ...)
{
	char	text[CLIENT_ERROR_MAX];
	va_list	ap;

	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	if (c)
		client_set_error(c, "%s", text);
	else
		client_detached_errorf("%s", text);
	return code;
}

elk_result_t
client_options_from_public(const elk_client_options_t* in, client_options_t* out)
{
	transport_t	transport;

	*out = (client_options_t){ .link = in->link, .framing = in->framing, .timeout_ms = in->timeout_ms,
				   .retries = in->retries, .byte_timeout_ms = in->byte_timeout_ms,
				   .mqtt = in->mqtt };
	if ((u32)in->link.kind > ELK_LINK_FD ||
	    (u32)in->framing > ELK_FRAMING_MQTT ||
	    !transport_from_pair(in->link.kind, in->framing, &transport) ||
	    !(transport_is(transport, TRANSPORT_CLIENT) ||
	      transport == XPORT_MQTT))
	{
		client_detached_errorf("a client cannot use framing %s on link %s",
				       elk_framing_name(in->framing), elk_link_name(in->link.kind));
		return ELK_ERR_INVALID;
	}
	out->transport = transport;
	return ELK_OK;
}

elk_result_t
client_new(const elk_client_options_t* pub, client_t** out)
{
	client_options_t resolved;
	arena_t*	arena;
	client_t*	c;
	const elk_tls_options_t* tls;
	u16		port = 0;
	elk_result_t	status;

	detached_error[0] = '\0';
	*out = NULL;
	if (!pub)
	{
		client_detached_errorf("options are required");
		return ELK_ERR_INVALID;
	}
	if (client_options_from_public(pub, &resolved) != ELK_OK)
		return ELK_ERR_INVALID;
	tls = resolved.link.kind == ELK_LINK_TCP ? &resolved.link.tcp.tls : NULL;
	if (tls &&
	    tls->enabled &&
	    resolved.transport != XPORT_TCP &&
	    resolved.transport != XPORT_MQTT)
	{
		client_detached_errorf("TLS is only available on a tcp link with mbap or mqtt framing");
		return ELK_ERR_INVALID;
	}
	if (tls &&
	    tls->enabled &&
	    !net_tls_supported())
	{
		client_detached_errorf("TLS is not available: built without TLS support");
		return ELK_ERR_UNSUPPORTED;
	}
	if (resolved.link.kind != ELK_LINK_SERIAL)
	{
		bool	is_tls = tls && tls->enabled;

		port = resolved.link.kind == ELK_LINK_TCP ? resolved.link.tcp.port : resolved.link.udp.port;
		if (port == 0)
		{
			port = resolved.transport == XPORT_MQTT ? (is_tls ? CLIENT_MQTT_TLS_PORT : CLIENT_MQTT_PORT) :
				is_tls ? CLIENT_TLS_PORT : CLIENT_DEFAULT_PORT;
		}
	}
	arena = ARENA_ALLOC();
	c     = arena ? ARENA_PUSH_ARRAY_ALIGNED(arena, client_t, 1, 16) : NULL;
	if (!c)
	{
		if (arena)
			arena_release(arena);
		client_detached_errorf("out of memory");
		return ELK_ERR_NOMEM;
	}
	c->arena = arena;
	c->o     = resolved;
	c->framing.kind = resolved.framing;
	if (c->o.timeout_ms == 0)
		c->o.timeout_ms = CLIENT_DEFAULT_TIMEOUT_MS;

	if (resolved.link.kind == ELK_LINK_SERIAL &&
	    resolved.framing == ELK_FRAMING_MODBUS_RTU &&
	    resolved.link.serial.data_bits != 0 &&
	    resolved.link.serial.data_bits != 8)
	{
		client_detached_errorf("invalid serial line settings (8 data bits for RTU, 7 or 8 "
				       "for ASCII, 1 or 2 stop bits, a standard baud rate)");
		arena_release(arena);
		return ELK_ERR_INVALID;
	}
	status = client_link_init(&c->link, &resolved.link, port);
	if (status != ELK_OK)
	{
		client_detached_errorf("%s", c->link.error);	/* before the client goes away */
		client_link_release(&c->link);
		arena_release(arena);
		return status;
	}
	if (resolved.transport == XPORT_MQTT)
	{
		const char*	id = resolved.mqtt.client_id ? resolved.mqtt.client_id : "elk-client";
		const char*	login;

		c->mqtt.retain = resolved.mqtt.retain;
		c->mqtt.qos    = resolved.mqtt.qos;
		if (resolved.mqtt.websocket)
		{
			client_detached_errorf("mqtt.websocket is for an endpoint: a client connects over TCP");
			goto bad;
		}
		if (resolved.mqtt.qos > 2)
		{
			client_detached_errorf("the MQTT QoS is 0, 1 or 2");
			goto bad;
		}
		if (resolved.mqtt.subscribe)
		{
			client_detached_errorf("subscribe is for a remote; a client uses elk_client_subscribe()");
			goto bad;
		}
		if (id[0] == '\0' ||
		    strlen(id) > MQTT_ID_MAX)
		{
			client_detached_errorf("an MQTT client id is 1 to %d bytes", MQTT_ID_MAX);
			goto bad;
		}
		login = mqtt_login_error(resolved.mqtt.username, resolved.mqtt.password);
		if (!login)
			login = mqtt_will_error(resolved.mqtt.will_topic, resolved.mqtt.will_message);
		if (login)
		{
			client_detached_errorf("%s", login);
			goto bad;
		}
		if (resolved.mqtt.username)
			snprintf(c->mqtt.username, sizeof(c->mqtt.username), "%s", resolved.mqtt.username);
		if (resolved.mqtt.will_topic)
			snprintf(c->mqtt.will_topic, sizeof(c->mqtt.will_topic), "%s", resolved.mqtt.will_topic);
		if (resolved.mqtt.will_message)
			snprintf(c->mqtt.will_message, sizeof(c->mqtt.will_message), "%s", resolved.mqtt.will_message);
		c->mqtt.will_retain = resolved.mqtt.will_retain;
		if (resolved.mqtt.password)
			snprintf(c->mqtt.password, sizeof(c->mqtt.password), "%s", resolved.mqtt.password);
		snprintf(c->mqtt.id, sizeof(c->mqtt.id), "%s", id);
	}
	*out = c;
	return ELK_OK;

bad:
	client_link_release(&c->link);
	arena_release(arena);
	return ELK_ERR_INVALID;
}

static void
disconnect(client_t* c)
{
	client_link_close(&c->link);
	c->rx_len      = 0;
	c->mqtt.up     = false;
	c->mqtt.rx_len = 0;
}

void
client_free(client_t* c)
{
	if (!c)
		return;
	client_mqtt_goodbye(c);
	disconnect(c);
	client_mqtt_release(c);
	client_link_release(&c->link);
	arena_release(c->arena);	/* the client lives in its own arena */
}

static inline bool
is_datagram(const client_t* c)
{
	return c->link.kind == ELK_LINK_UDP;
}

static inline bool
past(u64 deadline)
{
	return os_now_ms() >= deadline;
}

static inline int
remaining_ms(u64 deadline)
{
	u64 now = os_now_ms();

	return deadline > now ? (int)(deadline - now) : 0;
}

bool
client_wait_entry(const client_t* c, os_wait_entry_t* entry, u64* deadline_ms)
{
	if (!c || c->op == OP_IDLE)
		return false;
	*deadline_ms = c->op_deadline;
	client_link_wait(&c->link, c->op == OP_SEND, entry, deadline_ms);
	if (c->op == OP_RECV &&
	    c->op_started &&
	    c->o.byte_timeout_ms &&
	    c->op_last_byte_ms + c->o.byte_timeout_ms < c->op_deadline)
		*deadline_ms = c->op_last_byte_ms + c->o.byte_timeout_ms;
	return true;
}

/* Waits for the request in flight to be ready to step, up to its deadline. */
static void
wait_op(const client_t* c)
{
	os_wait_entry_t	pfd;
	u64		until;

	if (!client_wait_entry(c, &pfd, &until))
		return;
	for (;;)
	{
		int n = os_wait(&pfd, 1, remaining_ms(until));

		if (n < 0 && os_interrupted())
			continue;
		return;
	}
}

/* Brings the link up as far as it goes now: ELK_PENDING while the request goes on (c->op says
 * where: OP_LINK until the link is up, then OP_SEND), ELK_ERR_IO when it cannot. */
static elk_result_t
step_link(client_t* c)
{
	switch (client_link_step(&c->link, c->op_deadline))
	{
	case CLIENT_LINK_CONNECTED:
	{
		c->op = OP_SEND;
		return ELK_PENDING;
	} break;
	case CLIENT_LINK_PENDING: { return ELK_PENDING; } break;
	case CLIENT_LINK_FAILED: { return client_fail(c, ELK_ERR_IO, "%s", c->link.error); } break;
	default: { INVALID_CODE_PATH; } break;
	}
}

elk_result_t
client_connect(client_t* c)
{
	elk_result_t	st = ELK_PENDING;

	if (!c)
		return ELK_ERR_INVALID;
	if (client_link_up(&c->link))
		return ELK_OK;
	if (c->op != OP_IDLE)
		return client_fail(c, ELK_ERR_INVALID, "a request is in flight");
	c->op_deadline = os_now_ms() + c->o.timeout_ms;
	c->op          = OP_LINK;
	c->rx_len      = 0;
	client_link_begin(&c->link);
	while (c->op == OP_LINK && st == ELK_PENDING)
	{
		st = step_link(c);
		if (st == ELK_PENDING && c->op == OP_LINK)
			wait_op(c);
	}
	c->op = OP_IDLE;
	return st == ELK_PENDING ? ELK_OK : st;
}

/* Starts one attempt: frames the request and begins at the connection. */
static void
begin_attempt(client_t* c)
{
	u8 unit = c->op_unit;

	c->op_deadline  = os_now_ms() + c->o.timeout_ms;
	c->op_frame_len = client_framing_encode(&c->framing, c->op_frame, unit, c->op_req, c->op_req_len);
	c->op_sent      = 0;
	c->op_started   = false;
	c->rx_len       = 0;
	if (!client_link_up(&c->link))
	{
		c->op = OP_LINK;
		client_link_begin(&c->link);
		return;
	}
	c->op = OP_SEND;
	if (!client_link_is_stream(&c->link))
	{
		/* Anything already waiting belongs to an earlier request. */
		u8 scratch[16];

		while (client_link_read(&c->link, scratch, sizeof(scratch)) > 0)
			;
	}
}

/* Sends and receives (OP_SEND, OP_RECV) as far as the carrier allows: ELK_PENDING when it
 * would block, ELK_OK with the reply PDU copied, or a failure. */
static elk_result_t
step_exchange(client_t* c, u8* reply, u32 reply_capacity, u32* reply_size)
{
	u8 unit = c->op_unit;

	while (c->op == OP_SEND)
	{
		bool	manual = serial_rts_on(&c->link.rts);
		s64	n;

		if (c->op_sent == c->op_frame_len)
		{
			if (manual)
			{
				if (c->link.rts.phase == RTS_SEND)
					serial_rts_sent(&c->link.rts, c->op_frame_len);
				if (serial_rts_advance(&c->link.rts) != RTS_IDLE)
					return ELK_PENDING;
				/* The reply is awaited from the moment RTS is released. */
				c->op_deadline = os_now_ms() + c->o.timeout_ms;
			}
			if (c->op_broadcast)
			{
				*reply_size = 0;
				return ELK_OK;
			}
			c->op = OP_RECV;
			break;
		}
		if (manual)
		{
			if (c->link.rts.phase == RTS_IDLE)
			{
				serial_rts_begin(&c->link.rts);
				c->op_deadline = os_now_ms() + c->o.timeout_ms;
			}
			if (serial_rts_advance(&c->link.rts) != RTS_SEND)
				return ELK_PENDING;
		}
		n = client_link_write(&c->link, c->op_frame + c->op_sent, c->op_frame_len - c->op_sent);
		if (n < 0 && client_link_would_block(&c->link))
		{
			if (!past(c->op_deadline))
				return ELK_PENDING;
			disconnect(c);
			return client_fail(c, ELK_ERR_IO, "send: timed out");
		}
		if (n <= 0)
		{
			client_fail(c, ELK_ERR_IO, "send: %s", client_link_error_text(&c->link));
			disconnect(c);
			return ELK_ERR_IO;
		}
		c->op_sent += (u32)n;
	}

	for (;;)
	{
		const u8*	pdu     = NULL;
		u32		pdu_len = 0;
		u32		used    = 0;
		int		r       = c->rx_len ? client_framing_parse(&c->framing, is_datagram(c), c->rx, c->rx_len, unit, &pdu, &pdu_len, &used) : CLIENT_PARSE_MORE;
		s64		n;

		switch (r)
		{
		case CLIENT_PARSE_REPLY:
		{
			if (pdu_len > reply_capacity)
				return client_fail(c, ELK_ERR_FRAME, "reply of %u bytes does not fit the %u-byte buffer",
					    pdu_len, reply_capacity);
			memcpy(reply, pdu, pdu_len);
			*reply_size = pdu_len;
			c->rx_len  = 0;
			return ELK_OK;
		} break;
		case CLIENT_PARSE_SKIP:
		{
			memmove(c->rx, c->rx + used, c->rx_len - used);
			c->rx_len -= used;
			continue;
		} break;
		/* A datagram is one frame: a bad or short one is dropped. */
		case CLIENT_PARSE_BAD:
		{
			if (!is_datagram(c))
			{
				client_fail(c, ELK_ERR_FRAME, "malformed reply from unit %u", unit);
				disconnect(c);
				return ELK_ERR_FRAME;
			}
			c->rx_len = 0;
		} break;
		case CLIENT_PARSE_MORE:
		{
			if (is_datagram(c))
				c->rx_len = 0;
		} break;
		default: { INVALID_CODE_PATH; } break;
		}
		if (c->rx_len == sizeof(c->rx))
		{
			client_fail(c, ELK_ERR_FRAME, "reply from unit %u is longer than any frame", unit);
			disconnect(c);
			return ELK_ERR_FRAME;
		}

		n = client_link_read(&c->link, c->rx + c->rx_len, (u32)sizeof(c->rx) - c->rx_len);
		if (n < 0 && client_link_would_block(&c->link))
		{
			u64	wait_until = c->op_deadline;
			bool	stalled    = false;

			if (c->op_started &&
			    c->o.byte_timeout_ms &&
			    c->op_last_byte_ms + c->o.byte_timeout_ms < wait_until)
			{
				wait_until = c->op_last_byte_ms + c->o.byte_timeout_ms;
				stalled    = true;
			}
			if (!past(wait_until))
				return ELK_PENDING;
			if (client_link_is_stream(&c->link))
				disconnect(c);	/* a late reply must not answer the next request */
			if (stalled)
				return client_fail(c, ELK_ERR_TIMEOUT, "reply from unit %u stalled: no byte for %u ms", unit,
					    c->o.byte_timeout_ms);
			return client_fail(c, ELK_ERR_TIMEOUT, "no reply from unit %u within %u ms", unit,
				    c->o.timeout_ms);
		}
		if (n > 0)
		{
			c->op_started      = true;
			c->op_last_byte_ms = os_now_ms();
		}
		if (n < 0 || (n == 0 && !is_datagram(c)))
		{
			if (n < 0)
				client_fail(c, ELK_ERR_IO, "recv: %s", client_link_error_text(&c->link));
			else
				client_fail(c, ELK_ERR_IO, "connection closed without a reply");
			disconnect(c);
			return ELK_ERR_IO;
		}
		c->rx_len += (u32)n;
	}
}

elk_result_t
client_begin(client_t* c, u8 unit, const u8* req, u32 req_len)
{
	bool rtu_or_ascii;

	if (!c)
		return ELK_ERR_INVALID;
	if (c->op != OP_IDLE)
		return client_fail(c, ELK_ERR_INVALID, "a request is already in flight");
	c->error[0] = '\0';
	if (c->o.transport == XPORT_MQTT)
		return client_fail(c, ELK_ERR_INVALID, "this client speaks MQTT: use elk_client_read() and elk_client_write()");
	if (!req ||
	    req_len == 0 ||
	    req_len > MODBUS_MAX_PDU)
		return client_fail(c, ELK_ERR_INVALID, "a request needs 1 to %d bytes and a reply length", MODBUS_MAX_PDU);
	rtu_or_ascii   = client_framing_is_bus(&c->framing);
	c->op_broadcast = unit == 0 && rtu_or_ascii;
	if (unit == 0 && !c->op_broadcast)
		return client_fail(c, ELK_ERR_INVALID, "unit 0 is only the broadcast address in the RTU and ASCII modes");
	if (rtu_or_ascii && unit > 247)
		return client_fail(c, ELK_ERR_INVALID, "unit %u is outside 1-247", unit);

	c->op_unit     = unit;
	c->op_req_len  = req_len;
	c->op_attempts = c->o.retries;
	memcpy(c->op_req, req, req_len);
	begin_attempt(c);
	return ELK_OK;
}

elk_result_t
client_step(client_t* c, u8* reply, u32 reply_capacity, u32* reply_size)
{
	elk_result_t st;

	if (!c ||
	    !reply_size ||
	    (reply_capacity && !reply))
		return ELK_ERR_INVALID;
	if (c->op == OP_IDLE)
		return client_fail(c, ELK_ERR_INVALID, "no request in flight");
	*reply_size = 0;
	for (;;)
	{
		u8 before = c->op;

		st = c->op == OP_LINK ? step_link(c) : step_exchange(c, reply, reply_capacity, reply_size);
		if (st == ELK_PENDING)
		{
			if (c->op != before)	/* moved on: keep going until something has to be waited for */
				continue;
			return ELK_PENDING;
		}
		if (st == ELK_ERR_TIMEOUT && c->op_attempts > 0)
		{
			c->op_attempts--;
			begin_attempt(c);
			continue;
		}
		break;
	}
	c->op = OP_IDLE;
	if (st != ELK_OK || c->op_broadcast)
		return st;

	if (*reply_size >= 1 && reply[0] == (c->op_req[0] | 0x80))
	{
		if (*reply_size < 2)
			return client_fail(c, ELK_ERR_FRAME, "exception reply without a code");
		c->exception = reply[1];
		return client_fail(c, ELK_ERR_MODBUS_EXCEPTION, "unit %u answered function code 0x%02X with exception 0x%02X",
			    c->op_unit, c->op_req[0], reply[1]);
	}
	if (*reply_size < 1 || reply[0] != c->op_req[0])
		return client_fail(c, ELK_ERR_FRAME, "reply to function code 0x%02X has function code 0x%02X",
			    c->op_req[0], *reply_size ? reply[0] : 0);
	return ELK_OK;
}

void
client_cancel(client_t* c)
{
	if (!c || c->op == OP_IDLE)
		return;
	/* A half-sent or unanswered stream request must not be followed by another on the same
	 * connection. */
	if (client_link_is_stream(&c->link))
		disconnect(c);
	client_link_cancel(&c->link);
	c->op = OP_IDLE;
}

bool
client_busy(const client_t* c)
{
	return c && c->op != OP_IDLE;
}

elk_result_t
client_request(client_t* c, u8 unit, const u8* req, u32 req_len, u8* reply, u32 reply_capacity, u32* reply_size)
{
	elk_result_t	st;

	if (!c)
		return ELK_ERR_INVALID;
	if (!reply_size || (reply_capacity && !reply))
		return client_fail(c, ELK_ERR_INVALID, "a request needs 1 to %d bytes and a reply length", MODBUS_MAX_PDU);
	*reply_size = 0;
	st = client_begin(c, unit, req, req_len);
	if (st != ELK_OK)
		return st;
	while ((st = client_step(c, reply, reply_capacity, reply_size)) == ELK_PENDING)
		wait_op(c);
	return st;
}

transport_t
client_transport(const client_t* c)
{
	return c->o.transport;
}

client_mqtt_t*
client_mqtt_state(client_t* c)
{
	return &c->mqtt;
}

void
client_stream_close(client_t* c)
{
	disconnect(c);
}

elk_result_t
client_stream_send(client_t* c, const u8* data, u32 len, u64 deadline_ms)
{
	u32	sent = 0;

	while (sent < len)
	{
		s64	n = client_link_write(&c->link, data + sent, len - sent);

		if (n > 0)
		{
			sent += (u32)n;
			continue;
		}
		if (n < 0 &&
		    client_link_would_block(&c->link))
		{
			os_wait_entry_t	pfd = { .fd = client_link_fd(&c->link), .events = (short)client_link_events(&c->link, OS_WAIT_OUT) };

			if (past(deadline_ms))
			{
				disconnect(c);
				return client_fail(c, ELK_ERR_TIMEOUT, "sending to %s:%u timed out", c->link.host, c->link.port);
			}
			if (os_wait(&pfd, 1, remaining_ms(deadline_ms)) < 0 &&
			    !os_interrupted())
			{
				disconnect(c);
				return client_fail(c, ELK_ERR_IO, "waiting for %s:%u failed", c->link.host, c->link.port);
			}
			continue;
		}
		client_fail(c, ELK_ERR_IO, "send to %s:%u failed: %s", c->link.host, c->link.port, client_link_error_text(&c->link));
		disconnect(c);
		return ELK_ERR_IO;
	}
	return ELK_OK;
}

elk_result_t
client_stream_recv(client_t* c, u8* buf, u32 cap, u32* got, u64 deadline_ms)
{
	*got = 0;
	for (;;)
	{
		s64	n = client_link_read(&c->link, buf, cap);

		if (n > 0)
		{
			*got = (u32)n;
			return ELK_OK;
		}
		if (n == 0)
		{
			disconnect(c);
			return client_fail(c, ELK_ERR_IO, "%s:%u closed the connection", c->link.host, c->link.port);
		}
		if (client_link_would_block(&c->link))
		{
			os_wait_entry_t	pfd = { .fd = client_link_fd(&c->link), .events = (short)client_link_events(&c->link, OS_WAIT_IN) };

			if (past(deadline_ms))
				return client_fail(c, ELK_ERR_TIMEOUT, "no reply from %s:%u within the timeout", c->link.host, c->link.port);
			if (os_wait(&pfd, 1, remaining_ms(deadline_ms)) < 0 &&
			    !os_interrupted())
			{
				disconnect(c);
				return client_fail(c, ELK_ERR_IO, "waiting for %s:%u failed", c->link.host, c->link.port);
			}
			continue;
		}
		client_fail(c, ELK_ERR_IO, "receive from %s:%u failed: %s", c->link.host, c->link.port, client_link_error_text(&c->link));
		disconnect(c);
		return ELK_ERR_IO;
	}
}

u32
client_timeout_ms(const client_t* c)
{
	return c->o.timeout_ms;
}
