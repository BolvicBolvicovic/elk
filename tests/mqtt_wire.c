/* The server half of the MQTT 3.1.1 codec (util/mqtt_wire): every builder against its parser, packets
 * that lie about their lengths, the topic and filter rules, and the payload text rules. No sockets. */
#include "vtest.h"
#include "elk.h"
#include "util/mqtt_wire.h"
#include <math.h>
#include <string.h>

/* Splits the one packet in buf and parses its body with the matching parser. */
static bool
split(const u8* buf, u32 len, u8* first, const u8** body, u32* body_len)
{
	u32	used = 0;

	return mqtt_packet_split(buf, len, first, body, body_len, &used) == 1 &&
	       used == len;
}

/* A CONNECT of the client builder, parsed by the server parser. */
TEST(MqttWireConnectRoundTripsTheClientBuilder)
{
	u8		buf[MQTT_CONNECT_MAX];
	u8		first = 0;
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		len = mqtt_connect_frame(buf, sizeof(buf), "plant-1", "user", "secret", 30, NULL, NULL, false);
	mqtt_connect_t	c;

	ASSERT(len > 0);
	ASSERT(split(buf, len, &first, &body, &body_len));
	ASSERT(mqtt_parse_connect(first, body, body_len, &c));
	ASSERT_EQ(c.level, 4);
	ASSERT_EQ(c.clean_session, true);
	ASSERT_EQ(c.keepalive_s, 30);
	ASSERT_EQ(c.client_id_len, 7);
	ASSERT_EQ(c.client_id, (const u8*)"plant-1", 7);
	ASSERT_EQ(c.has_will, false);
	ASSERT_EQ(c.has_username, true);
	ASSERT_EQ(c.username_len, 4);
	ASSERT_EQ(c.username, (const u8*)"user", 4);
	ASSERT_EQ(c.has_password, true);
	ASSERT_EQ(c.password_len, 6);
	ASSERT_EQ(c.password, (const u8*)"secret", 6);

	len = mqtt_connect_frame(buf, sizeof(buf), "", NULL, NULL, 0, NULL, NULL, false);
	ASSERT(split(buf, len, &first, &body, &body_len));
	ASSERT(mqtt_parse_connect(first, body, body_len, &c));
	ASSERT_EQ(c.client_id_len, 0);
	ASSERT_EQ(c.has_username, false);
	ASSERT_EQ(c.has_password, false);
	ASSERT_EQ(c.keepalive_s, 0);
}

TEST(MqttWireConnectParsesAWill)
{
	/* "MQTT", level 4, flags: will, QoS 1, retain, clean; keep-alive 10; id "c"; will topic "t/w", message "bye" */
	static const u8	body[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x2E, 0, 10, 0, 1, 'c', 0, 3, 't', '/', 'w', 0, 3, 'b', 'y', 'e' };
	mqtt_connect_t	c;

	ASSERT(mqtt_parse_connect(MQTT_CONNECT, body, sizeof(body), &c));
	ASSERT_EQ(c.has_will, true);
	ASSERT_EQ(c.will_qos, 1);
	ASSERT_EQ(c.will_retain, true);
	ASSERT_EQ(c.will_topic_len, 3);
	ASSERT_EQ(c.will_topic, (const u8*)"t/w", 3);
	ASSERT_EQ(c.will_message_len, 3);
	ASSERT_EQ(c.will_message, (const u8*)"bye", 3);
}

TEST(MqttWireConnectRefusesMalformedPackets)
{
	static const u8	good[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x02, 0, 10, 0, 1, 'c' };
	static const u8	bad_name[] = { 0, 4, 'M', 'Q', 'T', 'X', 4, 0x02, 0, 10, 0, 1, 'c' };
	static const u8	reserved[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x03, 0, 10, 0, 1, 'c' };
	static const u8	will_qos_no_will[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x0A, 0, 10, 0, 1, 'c' };
	static const u8	will_retain_no_will[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x22, 0, 10, 0, 1, 'c' };
	static const u8	will_qos3[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x1E, 0, 10, 0, 1, 'c', 0, 1, 't', 0, 0 };
	static const u8	password_no_user[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x42, 0, 10, 0, 1, 'c', 0, 1, 'p' };
	static const u8	trailing[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x02, 0, 10, 0, 1, 'c', 0 };
	static const u8	id_overruns[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x02, 0, 10, 0, 9, 'c' };
	static const u8	name_overruns[] = { 0, 40, 'M', 'Q', 'T', 'T' };
	static const u8	wildcard_will[] = { 0, 4, 'M', 'Q', 'T', 'T', 4, 0x06, 0, 10, 0, 1, 'c', 0, 1, '#', 0, 0 };
	mqtt_connect_t	c;

	ASSERT(mqtt_parse_connect(MQTT_CONNECT, good, sizeof(good), &c));
	ASSERT(!mqtt_parse_connect(MQTT_PUBLISH, good, sizeof(good), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, bad_name, sizeof(bad_name), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, reserved, sizeof(reserved), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, will_qos_no_will, sizeof(will_qos_no_will), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, will_retain_no_will, sizeof(will_retain_no_will), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, will_qos3, sizeof(will_qos3), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, password_no_user, sizeof(password_no_user), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, trailing, sizeof(trailing), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, id_overruns, sizeof(id_overruns), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, name_overruns, sizeof(name_overruns), &c));
	ASSERT(!mqtt_parse_connect(MQTT_CONNECT, wildcard_will, sizeof(wildcard_will), &c));
	/* every truncation of a good packet is refused */
	for (u32 n = 0; n < sizeof(good); n++)
		ASSERT_MSG(!mqtt_parse_connect(MQTT_CONNECT, good, n, &c), "prefix of %u bytes", n);
}

TEST(MqttWirePublishRoundTripsTheBuilderAndReadsQos)
{
	u8		buf[64];
	u8		first = 0;
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		len = mqtt_publish_frame(buf, sizeof(buf), "boiler/temp", (const u8*)"21.5", 4, true);
	mqtt_publish_t	p;

	ASSERT(len > 0);
	ASSERT(split(buf, len, &first, &body, &body_len));
	ASSERT(mqtt_parse_publish(first, body, body_len, &p));
	ASSERT_EQ(p.qos, 0);
	ASSERT_EQ(p.retain, true);
	ASSERT_EQ(p.dup, false);
	ASSERT_EQ(p.topic_len, 11);
	ASSERT_EQ(p.topic, (const u8*)"boiler/temp", 11);
	ASSERT_EQ(p.packet_id, 0);
	ASSERT_EQ(p.payload_len, 4);
	ASSERT_EQ(p.payload, (const u8*)"21.5", 4);

	{	/* QoS 2, DUP: topic "a", id 0x0102, payload "x" */
		static const u8	qos2[] = { 0, 1, 'a', 1, 2, 'x' };

		ASSERT(mqtt_parse_publish(MQTT_PUBLISH | 0x08 | 0x04, qos2, sizeof(qos2), &p));
		ASSERT_EQ(p.qos, 2);
		ASSERT_EQ(p.dup, true);
		ASSERT_EQ(p.packet_id, 0x0102);
		ASSERT_EQ(p.payload_len, 1);
	}
	{	/* an empty payload is a valid publish */
		static const u8	empty[] = { 0, 1, 'a' };

		ASSERT(mqtt_parse_publish(MQTT_PUBLISH, empty, sizeof(empty), &p));
		ASSERT_EQ(p.payload_len, 0);
	}
}

TEST(MqttWirePublishRefusesMalformedPackets)
{
	static const u8	good[] = { 0, 1, 'a', 'x' };
	static const u8	no_id[] = { 0, 1, 'a' };
	static const u8	zero_id[] = { 0, 1, 'a', 0, 0 };
	static const u8	wildcard[] = { 0, 3, 'a', '/', '#' };
	static const u8	plus[] = { 0, 3, 'a', '+', 'b' };
	static const u8	empty_topic[] = { 0, 0, 'x' };
	static const u8	overrun[] = { 0, 9, 'a' };
	static const u8	nul[] = { 0, 2, 'a', 0 };
	mqtt_publish_t	p;

	ASSERT(mqtt_parse_publish(MQTT_PUBLISH, good, sizeof(good), &p));
	ASSERT(!mqtt_parse_publish(MQTT_SUBSCRIBE, good, sizeof(good), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH | 0x06, good, sizeof(good), &p));	/* QoS 3 */
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH | 0x08, good, sizeof(good), &p));	/* DUP with QoS 0 */
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH | 0x02, no_id, sizeof(no_id), &p));	/* QoS 1 without a packet id */
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH | 0x02, zero_id, sizeof(zero_id), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, wildcard, sizeof(wildcard), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, plus, sizeof(plus), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, empty_topic, sizeof(empty_topic), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, overrun, sizeof(overrun), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, nul, sizeof(nul), &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, good, 1, &p));
	ASSERT(!mqtt_parse_publish(MQTT_PUBLISH, good, 0, &p));
}

TEST(MqttWireSubscribeRoundTripsTheClientBuilder)
{
	u8		buf[64];
	u8		first = 0;
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		len = mqtt_subscribe_frame(buf, sizeof(buf), 7, "plant/+/temp", false);
	mqtt_subscribe_t sub;
	mqtt_filter_t	f;
	u32		offset = 0;

	ASSERT(split(buf, len, &first, &body, &body_len));
	ASSERT(mqtt_parse_subscribe(first, body, body_len, &sub));
	ASSERT_EQ(sub.unsubscribe, false);
	ASSERT_EQ(sub.packet_id, 7);
	ASSERT_EQ(sub.count, 1);
	ASSERT(mqtt_filter_next(&sub, &offset, &f));
	ASSERT_EQ(f.filter_len, 12);
	ASSERT_EQ(f.filter, (const u8*)"plant/+/temp", 12);
	ASSERT_EQ(f.qos, 0);
	ASSERT(!mqtt_filter_next(&sub, &offset, &f));

	len = mqtt_subscribe_frame(buf, sizeof(buf), 8, "plant/#", true);
	ASSERT(split(buf, len, &first, &body, &body_len));
	ASSERT(mqtt_parse_subscribe(first, body, body_len, &sub));
	ASSERT_EQ(sub.unsubscribe, true);
	ASSERT_EQ(sub.packet_id, 8);
	offset = 0;
	ASSERT(mqtt_filter_next(&sub, &offset, &f));
	ASSERT_EQ(f.filter_len, 7);
	ASSERT_EQ(f.qos, 0);
	ASSERT(!mqtt_filter_next(&sub, &offset, &f));
}

TEST(MqttWireSubscribeWalksSeveralFiltersAndRefusesBadLists)
{
	static const u8	three[] = { 0, 5, 0, 1, 'a', 0, 0, 1, 'b', 1, 0, 1, 'c', 2 };
	static const u8	no_list[] = { 0, 5 };
	static const u8	zero_id[] = { 0, 0, 0, 1, 'a', 0 };
	static const u8	bad_qos[] = { 0, 5, 0, 1, 'a', 3 };
	static const u8	no_qos[] = { 0, 5, 0, 1, 'a' };
	static const u8	overrun[] = { 0, 5, 0, 9, 'a', 0 };
	static const u8	unsub_qos_byte[] = { 0, 5, 0, 1, 'a', 0 };
	mqtt_subscribe_t sub;
	mqtt_filter_t	f;
	u32		offset = 0;
	u8		want_qos[] = { 0, 1, 2 };

	ASSERT(mqtt_parse_subscribe(MQTT_SUBSCRIBE, three, sizeof(three), &sub));
	ASSERT_EQ(sub.count, 3);
	for (u32 i = 0; i < 3; i++)
	{
		ASSERT(mqtt_filter_next(&sub, &offset, &f));
		ASSERT_EQ(f.filter_len, 1);
		ASSERT_EQ(f.qos, want_qos[i]);
	}
	ASSERT(!mqtt_filter_next(&sub, &offset, &f));
	ASSERT(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, no_list, sizeof(no_list), &sub));
	ASSERT(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, zero_id, sizeof(zero_id), &sub));
	ASSERT(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, bad_qos, sizeof(bad_qos), &sub));
	ASSERT(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, no_qos, sizeof(no_qos), &sub));
	ASSERT(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, overrun, sizeof(overrun), &sub));
	ASSERT(!mqtt_parse_subscribe(0x80, three, sizeof(three), &sub));		/* wrong reserved flags */
	ASSERT(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, three, 1, &sub));
	ASSERT(!mqtt_parse_subscribe(MQTT_UNSUBSCRIBE, no_list, sizeof(no_list), &sub));
	/* an UNSUBSCRIBE has no QoS bytes: a trailing one is a filter that overruns */
	ASSERT(!mqtt_parse_subscribe(MQTT_UNSUBSCRIBE, unsub_qos_byte, sizeof(unsub_qos_byte), &sub));
	for (u32 n = 0; n < sizeof(three); n++)
	{
		if (n == 6 || n == 10)
			continue;	/* whole entries */
		ASSERT_MSG(!mqtt_parse_subscribe(MQTT_SUBSCRIBE, three, n, &sub), "prefix of %u bytes", n);
	}
}

TEST(MqttWireParsesAcknowledgementsThatAreOnlyAPacketId)
{
	u8	buf[8];
	u16	id = 0;
	u8	types[] = { MQTT_PUBACK, MQTT_PUBREC, MQTT_PUBREL, MQTT_PUBCOMP, MQTT_UNSUBACK };

	for (u32 i = 0; i < sizeof(types); i++)
	{
		u32	len = mqtt_puback_frame(buf, sizeof(buf), types[i], 0x0102);

		ASSERT_EQ(len, 4);
		ASSERT(mqtt_parse_ack(buf[0], types[i], buf + 2, 2, &id));
		ASSERT_EQ(id, 0x0102);
		ASSERT(!mqtt_parse_ack(buf[0] ^ 0x10, types[i], buf + 2, 2, &id));	/* another type */
		ASSERT(!mqtt_parse_ack(buf[0], types[i], buf + 2, 1, &id));		/* short */
		ASSERT(!mqtt_parse_ack(buf[0], types[i], buf + 2, 3, &id));		/* long */
	}
	ASSERT(!mqtt_parse_ack(MQTT_PUBREL, MQTT_PUBREL, (const u8[]){ 0, 0 }, 2, &id));	/* id 0 */
	ASSERT(!mqtt_parse_ack(MQTT_PUBREL & 0xF0, MQTT_PUBREL, (const u8[]){ 0, 1 }, 2, &id));	/* PUBREL needs its 0b0010 flags */
}

TEST(MqttWireBuildsTheServerPackets)
{
	u8	buf[16];
	u8	codes[] = { 0, 0x80, 2 };

	ASSERT_EQ(mqtt_connack_frame(buf, sizeof(buf), false, 0), 4);
	ASSERT_EQ(buf, ((const u8[]){ 0x20, 2, 0, 0 }), 4);
	ASSERT_EQ(mqtt_connack_frame(buf, sizeof(buf), true, 5), 4);
	ASSERT_EQ(buf, ((const u8[]){ 0x20, 2, 1, 5 }), 4);
	ASSERT_EQ(mqtt_connack_frame(buf, 3, false, 0), 0);

	ASSERT_EQ(mqtt_suback_frame(buf, sizeof(buf), 0x0102, codes, 3), 7);
	ASSERT_EQ(buf, ((const u8[]){ 0x90, 5, 1, 2, 0, 0x80, 2 }), 7);
	ASSERT_EQ(mqtt_suback_frame(buf, 6, 1, codes, 3), 0);
	ASSERT_EQ(mqtt_suback_frame(buf, sizeof(buf), 1, codes, 0), 0);

	ASSERT_EQ(mqtt_unsuback_frame(buf, sizeof(buf), 0x0304), 4);
	ASSERT_EQ(buf, ((const u8[]){ 0xB0, 2, 3, 4 }), 4);
	ASSERT_EQ(mqtt_puback_frame(buf, sizeof(buf), MQTT_PUBACK, 9), 4);
	ASSERT_EQ(buf, ((const u8[]){ 0x40, 2, 0, 9 }), 4);
	ASSERT_EQ(mqtt_puback_frame(buf, sizeof(buf), MQTT_PUBREC, 9), 4);
	ASSERT_EQ(buf[0], 0x50);
	ASSERT_EQ(mqtt_puback_frame(buf, sizeof(buf), MQTT_PUBREL, 9), 4);
	ASSERT_EQ(buf[0], 0x62);
	ASSERT_EQ(mqtt_puback_frame(buf, sizeof(buf), MQTT_PUBCOMP, 9), 4);
	ASSERT_EQ(buf[0], 0x70);
	ASSERT_EQ(mqtt_puback_frame(buf, 3, MQTT_PUBACK, 9), 0);
	ASSERT_EQ(mqtt_pingresp_frame(buf, sizeof(buf)), 2);
	ASSERT_EQ(buf, ((const u8[]){ 0xD0, 0 }), 2);
	ASSERT_EQ(mqtt_pingresp_frame(buf, 1), 0);
}

TEST(MqttWireTopicNamesHaveNoWildcards)
{
	ASSERT(mqtt_topic_name_ok("a", 1));
	ASSERT(mqtt_topic_name_ok("boiler/temperature", 18));
	ASSERT(mqtt_topic_name_ok("$SYS/x", 6));
	ASSERT(mqtt_topic_name_ok("/a", 2));
	ASSERT(mqtt_topic_name_ok("a/", 2));
	ASSERT(mqtt_topic_name_ok("caf\xC3\xA9", 5));
	ASSERT(!mqtt_topic_name_ok("", 0));
	ASSERT(!mqtt_topic_name_ok("a/#", 3));
	ASSERT(!mqtt_topic_name_ok("a/+", 3));
	ASSERT(!mqtt_topic_name_ok("a\0b", 3));
	ASSERT(!mqtt_topic_name_ok("\xC3", 1));			/* truncated sequence */
	ASSERT(!mqtt_topic_name_ok("\xC0\x80", 2));		/* overlong NUL */
	ASSERT(!mqtt_topic_name_ok("\xED\xA0\x80", 3));		/* a surrogate */
	ASSERT(!mqtt_topic_name_ok("\xF4\x90\x80\x80", 4));	/* above U+10FFFF */
	ASSERT(!mqtt_topic_name_ok("\xFF", 1));
	{
		char	longest[MQTT_TOPIC_MAX + 1];

		memset(longest, 'x', sizeof(longest));
		ASSERT(mqtt_topic_name_ok(longest, MQTT_TOPIC_MAX));
		ASSERT(!mqtt_topic_name_ok(longest, MQTT_TOPIC_MAX + 1));
	}
}

TEST(MqttWireFiltersPlaceWildcardsOnWholeLevels)
{
	ASSERT(mqtt_filter_ok("a", 1));
	ASSERT(mqtt_filter_ok("#", 1));
	ASSERT(mqtt_filter_ok("+", 1));
	ASSERT(mqtt_filter_ok("a/b/c", 5));
	ASSERT(mqtt_filter_ok("a/#", 3));
	ASSERT(mqtt_filter_ok("a/+/c", 5));
	ASSERT(mqtt_filter_ok("+/+", 3));
	ASSERT(mqtt_filter_ok("+/a/#", 5));
	ASSERT(mqtt_filter_ok("/", 1));
	ASSERT(mqtt_filter_ok("a//b", 4));
	ASSERT(mqtt_filter_ok("$SYS/#", 6));
	ASSERT(!mqtt_filter_ok("", 0));
	ASSERT(!mqtt_filter_ok("a/#/c", 5));			/* # not last */
	ASSERT(!mqtt_filter_ok("a#", 2));			/* # not a whole level */
	ASSERT(!mqtt_filter_ok("#a", 2));
	ASSERT(!mqtt_filter_ok("a/b#", 4));
	ASSERT(!mqtt_filter_ok("##", 2));
	ASSERT(!mqtt_filter_ok("a+", 2));			/* + not a whole level */
	ASSERT(!mqtt_filter_ok("+a/b", 4));
	ASSERT(!mqtt_filter_ok("a/b+/c", 6));
	ASSERT(!mqtt_filter_ok("++", 2));
	ASSERT(!mqtt_filter_ok("a\0b", 3));
	ASSERT(!mqtt_filter_ok("\xFF", 1));
	{
		char	longest[MQTT_TOPIC_MAX + 1];

		memset(longest, 'x', sizeof(longest));
		ASSERT(mqtt_filter_ok(longest, MQTT_TOPIC_MAX));
		ASSERT(!mqtt_filter_ok(longest, MQTT_TOPIC_MAX + 1));
	}
}

/* Parses text as type; returns the reason (NULL on success) and the value. */
static const char*
parse(elk_value_type_t type, const char* text, elk_value_t* value)
{
	memset(value, 0, sizeof(*value));
	return mqtt_payload_parse(type, (const u8*)text, (u32)strlen(text), value);
}

TEST(MqttWirePayloadParsesBoolsAndIntegersWithRangeEdges)
{
	elk_value_t	v;

	ASSERT(parse(ELK_TYPE_BOOL, "true", &v) == NULL);
	ASSERT_EQ(v.type, ELK_TYPE_BOOL);
	ASSERT_EQ(v.value.as_bool, true);
	ASSERT(parse(ELK_TYPE_BOOL, "1", &v) == NULL);
	ASSERT_EQ(v.value.as_bool, true);
	ASSERT(parse(ELK_TYPE_BOOL, "false", &v) == NULL);
	ASSERT_EQ(v.value.as_bool, false);
	ASSERT(parse(ELK_TYPE_BOOL, "0", &v) == NULL);
	ASSERT_EQ(v.value.as_bool, false);
	ASSERT(parse(ELK_TYPE_BOOL, "yes", &v) != NULL);
	ASSERT(parse(ELK_TYPE_BOOL, "2", &v) != NULL);
	ASSERT(parse(ELK_TYPE_BOOL, "True", &v) != NULL);

	ASSERT(parse(ELK_TYPE_U16, "65535", &v) == NULL);
	ASSERT_EQ(v.value.as_u16, 65535);
	ASSERT(parse(ELK_TYPE_U16, "65536", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U16, "-1", &v) != NULL);
	ASSERT(parse(ELK_TYPE_S16, "-32768", &v) == NULL);
	ASSERT_EQ(v.value.as_s16, -32768);
	ASSERT(parse(ELK_TYPE_S16, "32767", &v) == NULL);
	ASSERT(parse(ELK_TYPE_S16, "32768", &v) != NULL);
	ASSERT(parse(ELK_TYPE_S16, "-32769", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U32, "4294967295", &v) == NULL);
	ASSERT_EQ(v.value.as_u32, 4294967295u);
	ASSERT(parse(ELK_TYPE_U32, "4294967296", &v) != NULL);
	ASSERT(parse(ELK_TYPE_S32, "-2147483648", &v) == NULL);
	ASSERT_EQ(v.value.as_s32, INT32_MIN);
	ASSERT(parse(ELK_TYPE_S32, "2147483648", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U64, "18446744073709551615", &v) == NULL);
	ASSERT_EQ(v.value.as_u64, UINT64_MAX);
	ASSERT(parse(ELK_TYPE_U64, "18446744073709551616", &v) != NULL);
	ASSERT(parse(ELK_TYPE_S64, "-9223372036854775808", &v) == NULL);
	ASSERT_EQ(v.value.as_s64, INT64_MIN);
	ASSERT(parse(ELK_TYPE_S64, "9223372036854775807", &v) == NULL);
	ASSERT_EQ(v.value.as_s64, INT64_MAX);
	ASSERT(parse(ELK_TYPE_S64, "9223372036854775808", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U16, "12.5", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U16, "abc", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U16, "-", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U16, "+5", &v) != NULL);
	ASSERT(parse(ELK_TYPE_U16, " 5", &v) != NULL);
}

TEST(MqttWirePayloadParsesFloatsAndBoundsTheLength)
{
	elk_value_t	v;
	char		big[80];

	ASSERT(parse(ELK_TYPE_F32, "21.5", &v) == NULL);
	ASSERT_EQ(v.type, ELK_TYPE_F32);
	ASSERT_EQ(v.value.as_f32, 21.5f);
	ASSERT(parse(ELK_TYPE_F64, "-1e3", &v) == NULL);
	ASSERT_EQ(v.value.as_f64, -1000.0);
	ASSERT(parse(ELK_TYPE_F64, "1.5x", &v) != NULL);
	ASSERT(parse(ELK_TYPE_F64, "x", &v) != NULL);
	ASSERT(parse(ELK_TYPE_F64, "", &v) != NULL);
	memset(big, '1', sizeof(big) - 1);
	big[sizeof(big) - 1] = '\0';
	big[63] = '\0';
	ASSERT(parse(ELK_TYPE_F64, big, &v) == NULL);		/* 63 bytes: still a number */
	big[63] = '1';
	big[64] = '\0';
	ASSERT(parse(ELK_TYPE_F64, big, &v) != NULL);		/* 64 bytes: too long */
	ASSERT(mqtt_payload_parse(ELK_TYPE_U16, NULL, 0, &v) != NULL);
}

TEST(MqttWirePayloadCopiesATextIntoTheBuffer)
{
	char		buf[8];
	elk_value_t	v = { 0 };

	v.text          = buf;
	v.text_capacity = sizeof(buf);
	ASSERT(mqtt_payload_parse(ELK_TYPE_STRING, (const u8*)"abc", 3, &v) == NULL);
	ASSERT_EQ(v.type, ELK_TYPE_STRING);
	ASSERT_EQ(buf, "abc");
	ASSERT(mqtt_payload_parse(ELK_TYPE_STRING, (const u8*)"1234567", 7, &v) == NULL);	/* exactly fills it with the NUL */
	ASSERT_EQ(buf, "1234567");
	ASSERT(mqtt_payload_parse(ELK_TYPE_STRING, (const u8*)"12345678", 8, &v) == mqtt_payload_no_room);
	ASSERT(mqtt_payload_parse(ELK_TYPE_STRING, (const u8*)"", 0, &v) == NULL);
	ASSERT_EQ(buf, "");
	v.text = NULL;
	ASSERT(mqtt_payload_parse(ELK_TYPE_STRING, (const u8*)"a", 1, &v) == mqtt_payload_no_room);
}

/* The builders and parsers hold up under every short buffer and every single-bit flip of valid packets. */
TEST(MqttWireParsersNeverReadPastTheBody)
{
	u8		buf[MQTT_CONNECT_MAX];
	u8		first = 0;
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		len = mqtt_connect_frame(buf, sizeof(buf), "plant-1", "user", "secret", 30, NULL, NULL, false);
	mqtt_connect_t	c;

	ASSERT(split(buf, len, &first, &body, &body_len));
	for (u32 bit = 0; bit < body_len * 8; bit++)
	{
		u8	copy[MQTT_CONNECT_MAX];

		memcpy(copy, body, body_len);
		copy[bit / 8] ^= (u8)(1u << (bit % 8));
		(void)mqtt_parse_connect(MQTT_CONNECT, copy, body_len, &c);	/* only the sanitizers judge it */
	}
	for (u32 n = 0; n <= body_len; n++)
	{
		u8	copy[MQTT_CONNECT_MAX];

		memcpy(copy, body, n);
		(void)mqtt_parse_connect(MQTT_CONNECT, copy, n, &c);
	}
}
