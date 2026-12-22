/**
 * @file
 * @brief Tests of the MQTT 5 properties and the broker's form of a message (util/mqtt5).
 */
#include "util/mqtt5.h"
#include "vlib/vtest.h"
#include <string.h>

/* Content type "t", message expiry 60 s, a user property a=b. */
static const u8 PROPS[] = { 0x03, 0, 1, 't', 0x02, 0, 0, 0, 60, 0x26, 0, 1, 'a', 0, 1, 'b' };

TEST(Mqtt5PropertiesAreChecked)
{
	static const u8	twice[] = { 0x01, 1, 0x01, 1 };
	static const u8	alias[] = { 0x23, 0, 1 };
	static const u8	cut[] = { 0x03, 0, 9, 't' };
	static const u8	bad_reply[] = { 0x08, 0, 1, '#' };

	ASSERT(mqtt5_properties_ok(PROPS, sizeof(PROPS), MQTT5_IN_PUBLISH));
	ASSERT(!mqtt5_properties_ok(PROPS, sizeof(PROPS), MQTT5_IN_SUBSCRIBE));
	ASSERT(!mqtt5_properties_ok(twice, sizeof(twice), MQTT5_IN_PUBLISH));
	ASSERT(!mqtt5_properties_ok(alias, sizeof(alias), MQTT5_IN_PUBLISH));	/* Topic Alias Maximum is 0 */
	ASSERT(!mqtt5_properties_ok(cut, sizeof(cut), MQTT5_IN_PUBLISH));
	ASSERT(!mqtt5_properties_ok(bad_reply, sizeof(bad_reply), MQTT5_IN_PUBLISH));
	ASSERT_EQ(mqtt5_property_number(PROPS, sizeof(PROPS), MQTT5_MESSAGE_EXPIRY, 0), 60u);
}

TEST(Mqtt5MessageCountsDownItsExpiryAndDropsPropertiesFor311)
{
	u8		kept[sizeof(PROPS)];
	u8		message[64];
	u8		wire[64];
	mqtt_publish_t	p;
	const u8*	props = NULL;
	u32		props_len = 0;
	u32		n = mqtt5_forwarded(PROPS, sizeof(PROPS), 100, kept);
	u32		len;
	u32		out;

	ASSERT_EQ(n, (u32)sizeof(PROPS));
	len = mqtt5_message(message, sizeof(message), "a/b", kept, n, (const u8*)"hi", 2, false);
	ASSERT(len > 0);
	len = mqtt_publish_set_qos(message, len, sizeof(message), 1, 7);
	ASSERT(!mqtt5_message_expired(message, len, 159));
	ASSERT(mqtt5_message_expired(message, len, 160));

	out = mqtt5_publish_wire(message, len, wire, sizeof(wire), true, 110, false);
	ASSERT(mqtt5_message_parse(wire, out, &p, &props, &props_len));
	ASSERT_EQ(p.packet_id, 7);
	ASSERT_EQ(props_len, (u32)sizeof(PROPS));
	ASSERT_EQ(mqtt5_property_number(props, props_len, MQTT5_MESSAGE_EXPIRY, 0), 50u);

	/* 3.1.1: topic, id and payload only */
	out = mqtt5_publish_wire(message, len, wire, sizeof(wire), false, 110, false);
	ASSERT_EQ(out, 11u);
	ASSERT_EQ(memcmp(wire + 9, "hi", 2), 0);

	/* expired: not sent, unless its delivery had started */
	ASSERT_EQ(mqtt5_publish_wire(message, len, wire, sizeof(wire), true, 200, false), 0u);
	out = mqtt5_publish_wire(message, len, wire, sizeof(wire), true, 200, true);
	ASSERT(mqtt5_message_parse(wire, out, &p, &props, &props_len));
	ASSERT_EQ(mqtt5_property_number(props, props_len, MQTT5_MESSAGE_EXPIRY, 0), 1u);
}

TEST(Mqtt5ParsesAcksAndSubscriptions)
{
	static const u8		refused[] = { 0, 9, 0x87 };
	static const u8		subscribe[] = { 0, 5, 0, 0, 1, 'a', 0x2D };
	static const u8		reserved[] = { 0, 5, 0, 0, 1, 'a', 0x40 };
	static const u8		with_id[] = { 0, 5, 2, 0x0B, 1, 0, 1, 'a', 0 };
	mqtt_subscribe_t	sub;
	mqtt_filter_t		f;
	u32			offset = 0;
	u16			id = 0;
	u8			reason = 0;

	ASSERT(mqtt5_parse_ack(MQTT_PUBREC, MQTT_PUBREC, refused, sizeof(refused), &id, &reason));
	ASSERT_EQ(id, 9);
	ASSERT_EQ(reason, MQTT5_NOT_AUTHORIZED);
	ASSERT(mqtt5_parse_subscribe(MQTT_SUBSCRIBE, subscribe, sizeof(subscribe), &sub));
	ASSERT(mqtt_filter_next(&sub, &offset, &f));
	ASSERT_EQ(f.qos, 0x2D);
	ASSERT(!mqtt5_parse_subscribe(MQTT_SUBSCRIBE, reserved, sizeof(reserved), &sub));
	ASSERT(!mqtt5_parse_subscribe(MQTT_SUBSCRIBE, with_id, sizeof(with_id), &sub));
}
