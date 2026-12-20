/**
 * @file
 * @brief What elk_client_read() and elk_client_write() do on an MQTT client (the retained value of a
 *        topic, a publish), and the subscriptions into a mailbox, as elk_value_t of the type of an
 *        elk_target_t.
 */
#include "api/client_mqtt_api.h"
#include "elk.h"
#include "client/client.h"
#include "client/mailbox.h"
#include "os/os_time.h"
#include "util/ids.h"
#include "util/log.h"
#include "util/mqtt_wire.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/** @brief The largest payload a read takes and a publish sends. */
enum
{
	PAYLOAD_MAX = 256,
};

/* The topic (or topic filter) of the target, or NULL when it has no MQTT id. */
static const char*
topic_of(const elk_target_t* target)
{
	const elk_id_t*	id = ids_find(target->ids, ELK_PROTOCOL_COUNT, ELK_PROTOCOL_MQTT);

	return id ? id->mqtt : NULL;
}

/* Checks the target of an MQTT read or write: it has a topic and a type. */
static elk_result_t
check(elk_client_t* client, const elk_target_t* target, const void* value)
{
	unsigned	type = target ? target->type : 0;

	if (!client ||
	    !target ||
	    !value)
		return ELK_ERR_INVALID;
	if (!topic_of(target) ||
	    !topic_of(target)[0])
		return client_fail(client, ELK_ERR_INVALID, "an MQTT target needs an MQTT id, the topic");
	if (type > ELK_TYPE_STRING)
		return client_fail(client, ELK_ERR_INVALID, "the target has no valid type");
	if (target->count > 1)
		return client_fail(client, ELK_ERR_INVALID, "an MQTT target is one value: count must be 0 or 1");
	return ELK_OK;
}

/* Parses the payload of a message as the type of the target into value. */
static elk_result_t
payload_to_value(elk_client_t* client, elk_value_type_t type, const u8* payload, u32 n, elk_value_t* value)
{
	const char*	reason = mqtt_payload_parse(type, payload, n, value);

	if (!reason)
		return ELK_OK;
	if (reason == mqtt_payload_no_room)
		return client_fail(client, ELK_ERR_INVALID,
			    "the text buffer is too small: the payload takes %u bytes and a NUL", n);
	if (n > 0 &&
	    n < 64)
		return client_fail(client, ELK_ERR_FRAME, "the payload '%.*s' %s", (int)n, (const char*)payload, reason);
	return client_fail(client, ELK_ERR_FRAME, "the payload %s", reason);
}

/* The payload text of a value, which is of the type of the target; returns its length, or 0 after setting the message. */
static u32
value_to_payload(elk_client_t* client, elk_value_type_t type, const elk_value_t* value, u8 out[PAYLOAD_MAX])
{
	char	text[64];

	if ((unsigned)value->type != (unsigned)type)
	{
		client_fail(client, ELK_ERR_INVALID, "the value is not of the type of the target");
		return 0;
	}
	switch (type)
	{
		case ELK_TYPE_STRING:
		{
			size_t	n = value->text ? strlen(value->text) : 0;

			if (n == 0 ||
			    n > 200)
			{
				client_fail(client, ELK_ERR_INVALID, "a text is 1 to 200 bytes");
				return 0;
			}
			memcpy(out, value->text, n);
			return (u32)n;
		}
		case ELK_TYPE_BOOL:	mqtt_text_bool(text, sizeof(text), value->value.as_bool); break;
		case ELK_TYPE_U16:	mqtt_text_uint(text, sizeof(text), value->value.as_u16); break;
		case ELK_TYPE_S16:	mqtt_text_int(text, sizeof(text), value->value.as_s16); break;
		case ELK_TYPE_U32:	mqtt_text_uint(text, sizeof(text), value->value.as_u32); break;
		case ELK_TYPE_S32:	mqtt_text_int(text, sizeof(text), value->value.as_s32); break;
		case ELK_TYPE_U64:	mqtt_text_uint(text, sizeof(text), value->value.as_u64); break;
		case ELK_TYPE_S64:	mqtt_text_int(text, sizeof(text), value->value.as_s64); break;
		case ELK_TYPE_F32:	mqtt_float_text(text, sizeof(text), (f64)value->value.as_f32, true); break;
		case ELK_TYPE_F64:	mqtt_float_text(text, sizeof(text), value->value.as_f64, false); break;
		default:		INVALID_CODE_PATH;
	}
	memcpy(out, text, strlen(text));
	return (u32)strlen(text);
}

elk_result_t
client_value_mqtt_read(elk_client_t* client, const elk_target_t* target, elk_value_t* out)
{
	u8		payload[PAYLOAD_MAX];
	u32		n = 0;
	elk_result_t	result = check(client, target, out);

	if (result != ELK_OK)
		return result;
	result = client_mqtt_read(client, topic_of(target), payload, sizeof(payload), &n);
	if (result != ELK_OK)
		return result;
	return payload_to_value(client, target->type, payload, n, out);
}

elk_result_t
client_value_mqtt_write(elk_client_t* client, const elk_target_t* target, const elk_value_t* value)
{
	u8		payload[PAYLOAD_MAX];
	u32		n = 0;
	elk_result_t	result = check(client, target, value);

	if (result != ELK_OK)
		return result;
	n = value_to_payload(client, target->type, value, payload);
	return n == 0 ? ELK_ERR_INVALID : client_mqtt_write(client, topic_of(target), payload, n);
}

/* A subscription needs a client that speaks MQTT, a topic filter in the target and a type. */
static elk_result_t
check_subscription(elk_client_t* client, const elk_target_t* target, elk_mailbox_t* mailbox)
{
	unsigned	type = target ? target->type : 0;

	if (!client ||
	    !target ||
	    !mailbox)
		return ELK_ERR_INVALID;
	if (client_transport(client) != XPORT_MQTT)
		return client_fail(client, ELK_ERR_INVALID, "this client speaks Modbus, which has no subscriptions");
	if (!topic_of(target) ||
	    !topic_of(target)[0])
		return client_fail(client, ELK_ERR_INVALID, "a subscription needs an MQTT id, the topic filter");
	if (type > ELK_TYPE_STRING)
		return client_fail(client, ELK_ERR_INVALID, "the target has no valid type");
	if (target->count > 1)
		return client_fail(client, ELK_ERR_INVALID, "an MQTT target is one value: count must be 0 or 1");
	return ELK_OK;
}

elk_result_t
elk_mailbox_create(elk_mailbox_t** out)
{
	if (!out)
		return ELK_ERR_INVALID;
	*out = mailbox_new();
	if (!*out)
		return client_fail(NULL, ELK_ERR_NOMEM, "out of memory creating a mailbox");
	return ELK_OK;
}

void
elk_mailbox_destroy(elk_mailbox_t* mailbox)
{
	mailbox_free(mailbox);
}

elk_result_t
elk_client_subscribe(elk_client_t* client, const elk_target_t* target, elk_mailbox_t* mailbox)
{
	elk_result_t	result = check_subscription(client, target, mailbox);

	if (result != ELK_OK)
		return result;
	return client_mqtt_subscribe(client, topic_of(target), (u8)(target->type), mailbox);
}

elk_result_t
elk_client_unsubscribe(elk_client_t* client, const elk_target_t* target, elk_mailbox_t* mailbox)
{
	elk_result_t	result = check_subscription(client, target, mailbox);

	if (result != ELK_OK)
		return result;
	return client_mqtt_unsubscribe(client, topic_of(target), mailbox);
}

uint64_t
elk_mailbox_dropped(const elk_mailbox_t* mailbox)
{
	return mailbox ? mailbox->dropped : 0;
}

elk_result_t
elk_mailbox_receive(elk_mailbox_t* mailbox, uint32_t timeout_ms, elk_message_t* out)
{
	u64		deadline;
	elk_result_t	last = ELK_ERR_TIMEOUT;

	if (!mailbox ||
	    !out)
		return ELK_ERR_INVALID;
	if (mailbox->client_count == 0 &&
	    mailbox->count == 0)
		return client_fail(NULL, ELK_ERR_INVALID, "no client is subscribed into this mailbox");
	deadline = os_now_ms() + timeout_ms;
	for (;;)
	{
		mailbox_msg_t	m;
		u64		now;
		bool		progress = false;

		while (mailbox_pop(mailbox, &m))
		{
			elk_value_t	value = { .text = out->text, .text_capacity = sizeof(out->text) };

			if (payload_to_value(NULL, (elk_value_type_t)m.type, m.payload, m.len, &value) != ELK_OK)
			{
				mailbox->dropped++;	/* not a value of the type of its subscription */
				continue;
			}
			snprintf(out->topic, sizeof(out->topic), "%s", m.topic);
			out->value   = value;
			if (value.type == ELK_TYPE_STRING)
			{
				out->value.text      = NULL;		/* the text stays in out->text */
				out->value.text_capacity = 0;
			}
			out->time_ms = m.time_ms;
			return ELK_OK;
		}
		now = os_now_ms();
		/* One client is waited for until the deadline; with several, each in turn for a short slice. */
		for (u32 i = 0; i < mailbox->client_count; i++)
		{
			client_t*	c = mailbox->clients[i];
			u64		until = mailbox->client_count == 1 ? deadline : now + 10 < deadline ? now + 10 : deadline;
			elk_result_t	result = client_mqtt_pump(c, until);

			if (result == ELK_OK)
				progress = true;
			else if (result != ELK_ERR_TIMEOUT)
				last = result;
		}
		if (progress)
			continue;
		if (last != ELK_ERR_TIMEOUT)
			return last;
		if (os_now_ms() >= deadline)
			return client_fail(NULL, ELK_ERR_TIMEOUT, "no message arrived within %u ms", timeout_ms);
	}
}
