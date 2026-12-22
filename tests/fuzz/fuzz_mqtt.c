/**
 * @file
 * @brief Fuzzes the server half of the MQTT codec: the packet splitter, the CONNECT, PUBLISH and
 *        SUBSCRIBE/UNSUBSCRIBE parsers (whose strings must stay inside the body and whose filter
 *        list must walk to exactly its count), the topic and filter rules, and the payload text
 *        parser for every value type.
 */
#include "fuzz_common.h"
#include "util/mqtt5.h"
#include "util/mqtt_wire.h"

/* Whether [p, p + n) lies inside [body, body + len). */
static bool
inside(const u8* p, u32 n, const u8* body, u32 len)
{
	return n == 0 ||
	       (p >= body && p + n <= body + len);
}

int
LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
	const u8*	body;
	u8		first;
	u32		len;

	if (size < 2 || size > 2048)
		return 0;
	first = data[1];
	body  = data + 2;
	len   = (u32)size - 2;
	switch (data[0] % 7)
	{
		case 6:
		{
			u8			kept[2048];
			u8			wire[2100];
			mqtt_publish_t		p;
			mqtt_subscribe_t	sub;
			const u8*		props = NULL;
			u32			props_len = 0;
			u16			id;
			u8			reason;

			(void)mqtt5_parse_subscribe(first, body, len, &sub);
			(void)mqtt5_parse_ack(first, first, body, len, &id, &reason);
			if (mqtt5_properties_ok(body, len, MQTT5_IN_PUBLISH))
				FUZZ_CHECK(mqtt5_forwarded(body, len, 5, kept) <= len);
			if (mqtt5_message_parse(data + 1, (u32)size - 1, &p, &props, &props_len))
			{
				FUZZ_CHECK(props >= data + 1 && props + props_len <= data + size);
				(void)mqtt5_publish_wire(data + 1, (u32)size - 1, wire, sizeof(wire), first & 1, 5, false);
			}
		} break;
		case 0:
		{
			mqtt_connect_t	c;

			if (mqtt_parse_connect(first, body, len, &c))
			{
				FUZZ_CHECK(inside(c.client_id, c.client_id_len, body, len));
				FUZZ_CHECK(inside(c.will_topic, c.will_topic_len, body, len));
				FUZZ_CHECK(inside(c.will_message, c.will_message_len, body, len));
				FUZZ_CHECK(inside(c.username, c.username_len, body, len));
				FUZZ_CHECK(inside(c.password, c.password_len, body, len));
				FUZZ_CHECK(!c.has_password || c.has_username || c.level == 5);	/* MQTT 5 allows it */
				FUZZ_CHECK(c.will_qos <= 2);
			}
		} break;
		case 1:
		{
			mqtt_publish_t	p;

			if (mqtt_parse_publish(first, body, len, &p))
			{
				FUZZ_CHECK(inside(p.topic, p.topic_len, body, len));
				FUZZ_CHECK(inside(p.payload, p.payload_len, body, len));
				FUZZ_CHECK(mqtt_topic_name_ok((const char*)p.topic, p.topic_len));
				FUZZ_CHECK(p.qos <= 2);
				FUZZ_CHECK((p.qos > 0) == (p.packet_id != 0));
			}
		} break;
		case 2:
		case 3:
		{
			mqtt_subscribe_t	sub;
			mqtt_filter_t		f;
			u32			offset = 0;
			u32			seen = 0;

			if (mqtt_parse_subscribe(data[0] % 6 == 2 ? MQTT_SUBSCRIBE : MQTT_UNSUBSCRIBE, body, len, &sub))
			{
				FUZZ_CHECK(sub.count > 0 && sub.packet_id != 0);
				while (mqtt_filter_next(&sub, &offset, &f))
				{
					FUZZ_CHECK(inside(f.filter, f.filter_len, body, len));
					FUZZ_CHECK(f.qos <= 2);
					(void)mqtt_filter_ok((const char*)f.filter, f.filter_len);
					seen++;
				}
				FUZZ_CHECK(seen == sub.count && offset == sub.list_len);
			}
		} break;
		case 4:
		{
			u8		out[8];
			const u8*	b = NULL;
			u32		b_len = 0;
			u32		used = 0;
			u8		f = 0;
			int		split = mqtt_packet_split(data + 1, (u32)size - 1, &f, &b, &b_len, &used);

			FUZZ_CHECK(split >= -1 && split <= 1);
			if (split == 1)
				FUZZ_CHECK(used <= size - 1 && b >= data + 1 && b + b_len <= data + size && used >= b_len + 2);
			(void)out;
			if (mqtt_filter_ok((const char*)body, len))
				FUZZ_CHECK(len > 0 && len <= MQTT_TOPIC_MAX);
		} break;
		default:
		{
			static const elk_value_type_t	types[] = { ELK_TYPE_BOOL, ELK_TYPE_U16, ELK_TYPE_S16, ELK_TYPE_U32,
				ELK_TYPE_S32, ELK_TYPE_U64, ELK_TYPE_S64, ELK_TYPE_F32, ELK_TYPE_F64, ELK_TYPE_STRING };
			char		text[16];
			elk_value_t	v = { 0 };

			v.text          = text;
			v.text_capacity = sizeof(text);
			for (u32 i = 0; i < sizeof(types) / sizeof(types[0]); i++)
			{
				const char*	reason = mqtt_payload_parse(types[i], body, len, &v);

				FUZZ_CHECK(reason != NULL || (unsigned)v.type == (unsigned)types[i]);
				v.text          = text;
				v.text_capacity = sizeof(text);
			}
		} break;
	}
	return 0;
}
