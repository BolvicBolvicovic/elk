/**
 * @file
 * @brief What MQTT 5 adds to the wire for the broker: properties, and the form it keeps a message in (no
 *        state, no I/O).
 *
 * The broker's form of a message is a PUBLISH packet laid out as MQTT 5 has it: topic, packet id for
 * QoS 1 and 2, a property block and the payload. It holds the properties a broker passes on, and the
 * Message Expiry Interval as the second at which the message expires. mqtt5_publish_wire() makes the
 * packet a client of either version is sent. mqtt_publish_set_qos() and mqtt_publish_set_id() work on
 * the broker's form too.
 */
#ifndef MQTT5_H
#define MQTT5_H

#include "util/mqtt_wire.h"

typedef struct mqtt5_property_t mqtt5_property_t;

/** @brief Property identifiers (MQTT 5, 2.2.2.2). */
enum
{
	MQTT5_PAYLOAD_FORMAT		= 0x01,
	MQTT5_MESSAGE_EXPIRY		= 0x02,
	MQTT5_CONTENT_TYPE		= 0x03,
	MQTT5_RESPONSE_TOPIC		= 0x08,
	MQTT5_CORRELATION_DATA		= 0x09,
	MQTT5_SUBSCRIPTION_ID		= 0x0B,
	MQTT5_SESSION_EXPIRY		= 0x11,
	MQTT5_ASSIGNED_CLIENT_ID	= 0x12,
	MQTT5_AUTH_METHOD		= 0x15,
	MQTT5_AUTH_DATA			= 0x16,
	MQTT5_REQUEST_PROBLEM_INFO	= 0x17,
	MQTT5_WILL_DELAY		= 0x18,
	MQTT5_REQUEST_RESPONSE_INFO	= 0x19,
	MQTT5_REASON_STRING		= 0x1F,
	MQTT5_RECEIVE_MAXIMUM		= 0x21,
	MQTT5_TOPIC_ALIAS_MAXIMUM	= 0x22,
	MQTT5_TOPIC_ALIAS		= 0x23,
	MQTT5_USER_PROPERTY		= 0x26,
	MQTT5_MAXIMUM_PACKET_SIZE	= 0x27,
	MQTT5_SUBSCRIPTION_IDS_AVAILABLE = 0x29,
	MQTT5_SHARED_AVAILABLE		= 0x2A,
};

/** @brief Reason codes the broker sends or acts on. */
enum
{
	MQTT5_SUCCESS			= 0x00,
	MQTT5_DISCONNECT_WITH_WILL	= 0x04,
	MQTT5_NO_SUBSCRIPTION		= 0x11,
	MQTT5_UNSPECIFIED		= 0x80,
	MQTT5_IMPLEMENTATION_ERROR	= 0x83,
	MQTT5_BAD_CLIENT_ID		= 0x85,
	MQTT5_BAD_LOGIN			= 0x86,
	MQTT5_NOT_AUTHORIZED		= 0x87,
	MQTT5_BAD_AUTH_METHOD		= 0x8C,
	MQTT5_SESSION_TAKEN_OVER	= 0x8E,
	MQTT5_BAD_TOPIC_FILTER		= 0x8F,
	MQTT5_QUOTA_EXCEEDED		= 0x97,
	MQTT5_BAD_PAYLOAD_FORMAT	= 0x99,
	MQTT5_NO_SHARED			= 0x9E,
};

/** @brief The options byte of a subscription; bits 0 and 1 are the QoS. */
enum
{
	MQTT5_NO_LOCAL			= 0x04,
	MQTT5_RETAIN_AS_PUBLISHED	= 0x08,
	MQTT5_RETAIN_HANDLING		= 0x30,	/**< the mask: 0 send retained, 0x10 only to a new subscription, 0x20 never */
};

/** @brief The packets a property block is read from, for mqtt5_properties_ok(). */
enum
{
	MQTT5_IN_CONNECT,
	MQTT5_IN_WILL,
	MQTT5_IN_PUBLISH,
	MQTT5_IN_SUBSCRIBE,
	MQTT5_IN_UNSUBSCRIBE,
	MQTT5_IN_DISCONNECT,
	MQTT5_IN_ACK,
};

/** @brief One property of a block. */
struct mqtt5_property_t
{
	u8		id;
	u32		number;		/**< a byte, two byte, four byte or variable byte integer */
	const u8*	data;		/**< a string or binary value; a user property's name */
	u32		len;
	const u8*	value;		/**< a user property's value */
	u32		value_len;
	u32		start;		/**< where the property begins in the block */
	u32		size;		/**< bytes it takes there, the identifier included */
};

/** @brief Reads the property at @p *offset (start at 0) of a block and moves past it; false at the end or on a malformed one. */
bool	mqtt5_property_next(const u8* props, u32 len, u32* offset, mqtt5_property_t* out);

/** @brief Finds the first property @p id of a block that was checked. */
bool	mqtt5_property_find(const u8* props, u32 len, u8 id, mqtt5_property_t* out);

/** @brief The number of property @p id of a checked block, or @p fallback. */
u32	mqtt5_property_number(const u8* props, u32 len, u8 id, u32 fallback);

/** @brief Whether every property of the block is well formed, belongs to the packet @p in, has a legal value and, but for a user property, comes once. */
bool	mqtt5_properties_ok(const u8* props, u32 len, int in);

/** @brief Reads the property length at @p *pos of a body and gives the block, moving past it. */
bool	mqtt5_block(const u8* body, u32 len, u32* pos, const u8** props, u32* props_len);

/** @brief Parses a SUBSCRIBE or UNSUBSCRIBE of MQTT 5; the `qos` of a filter is its options byte. False when malformed. */
bool	mqtt5_parse_subscribe(u8 first, const u8* body, u32 len, mqtt_subscribe_t* out);

/** @brief Parses a PUBACK, PUBREC, PUBREL or PUBCOMP of MQTT 5; @p first must be exactly @p type. */
bool	mqtt5_parse_ack(u8 first, u8 type, const u8* body, u32 len, u16* packet_id, u8* reason);

/**
 * @brief Copies the properties of a client's message that a broker passes on, the expiry interval as the
 *        second @p now_s plus the interval. @p out holds at least @p len bytes; returns the bytes written.
 */
u32	mqtt5_forwarded(const u8* props, u32 len, u32 now_s, u8* out);

/** @brief Builds a QoS 0 message in the broker's form; returns its length, or 0 when it does not fit @p cap. */
u32	mqtt5_message(u8* out, u32 cap, const char* topic, const u8* props, u32 props_len, const u8* payload,
		      u32 payload_len, bool retain);

/** @brief Gives topic, properties and payload of a message in the broker's form. */
bool	mqtt5_message_parse(const u8* frame, u32 len, mqtt_publish_t* out, const u8** props, u32* props_len);

/** @brief Whether a message in the broker's form is past its expiry at second @p now_s. */
bool	mqtt5_message_expired(const u8* frame, u32 len, u32 now_s);

/**
 * @brief Makes the PUBLISH a client is sent from a message in the broker's form.
 *
 * MQTT 3.1.1 drops the properties; MQTT 5 gets them, the expiry as the seconds left. An expired message
 * gives 0 unless its delivery already @p started (a resend), which leaves 1 second.
 *
 * @return The length of the packet in @p out, or 0.
 */
u32	mqtt5_publish_wire(const u8* frame, u32 len, u8* out, u32 cap, bool v5, u32 now_s, bool started);

#endif
