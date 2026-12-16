/**
 * @file
 * @brief MQTT 3.1.1 wire helpers shared by the publisher and the client: packet builders, the
 *        packet parser and the text of a value (no state, no I/O).
 */
#ifndef MQTT_WIRE_H
#define MQTT_WIRE_H

#include "elk.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/** @brief MQTT control packet types (the high nibble of the fixed header) and the flags used. */
enum
{
	MQTT_CONNECT	= 0x10,
	MQTT_CONNACK	= 0x20,
	MQTT_PUBLISH	= 0x30,
	MQTT_SUBSCRIBE	= 0x82,		/**< with its reserved flags (0b0010) */
	MQTT_SUBACK	= 0x90,
	MQTT_UNSUBSCRIBE = 0xA2,	/**< with its reserved flags (0b0010) */
	MQTT_UNSUBACK	= 0xB0,
	MQTT_PINGREQ	= 0xC0,
	MQTT_PINGRESP	= 0xD0,
	MQTT_DISCONNECT	= 0xE0,
	MQTT_TOPIC_MAX	= 255,		/**< longest topic the client sends or matches */
	MQTT_ID_MAX	= 64,		/**< longest client id */
	MQTT_CREDENTIAL_MAX = ELK_MAX_MQTT_CREDENTIAL,	/**< longest user name or password elk sends */
	MQTT_CONNECT_MAX = 352,		/**< bytes that hold any CONNECT elk builds */
};

/** @brief Writes @p len as an MQTT remaining-length varint at @p out; returns the bytes written. */
u32	mqtt_varint(u32 len, u8 out[4]);

/** @brief Appends an MQTT UTF-8 string (2-byte length and the bytes) to @p frame. */
void	mqtt_string(u8* frame, u32* len, const char* text, u32 n);

/** @brief Writes the payload text of a bool ("true" or "false"), a signed or an unsigned integer (decimal digits); returns its length. */
u32	mqtt_text_bool(char* out, u32 cap, bool value);
u32	mqtt_text_int(char* out, u32 cap, s64 value);
u32	mqtt_text_uint(char* out, u32 cap, u64 value);

/** @brief Writes the shortest text that parses back to the same value (through float for an f32 value, through double otherwise). */
void	mqtt_float_text(char* out, u32 cap, f64 value, bool as_float32);

/**
 * @brief Builds a CONNECT (clean session) in @p out of @p cap bytes; returns its length, or 0 when it does not fit.
 *
 * 0 also when the client id is longer than MQTT_ID_MAX, a credential longer than MQTT_CREDENTIAL_MAX, or
 * a password comes without a user name (3.1.1). @p username and @p password may be NULL or empty (not sent).
 * @p cap of MQTT_CONNECT_MAX always fits. A keep-alive of 0 turns the broker's keep-alive check off.
 */
u32	mqtt_connect_frame(u8* out, u32 cap, const char* client_id, const char* username, const char* password,
			   u16 keepalive_s);

/**
 * @brief Why a user name and password cannot go into a CONNECT, or NULL: more than MQTT_CREDENTIAL_MAX bytes, or a
 *        password with no user name. NULL or empty means not sent.
 */
const char*	mqtt_login_error(const char* username, const char* password);

/** @brief The reason of a CONNACK return code 1 to 5 as text ("unknown" for any other). */
const char*	mqtt_connack_text(u8 code);

/** @brief Builds a QoS 0 PUBLISH, with the retain flag set when @p retain; returns its length, or 0 when it does not fit @p cap. */
u32	mqtt_publish_frame(u8* out, u32 cap, const char* topic, const u8* payload, u32 payload_len, bool retain);

/** @brief Builds a SUBSCRIBE (QoS 0) or, with @p unsubscribe, an UNSUBSCRIBE for one topic; returns its length, or 0 when it does not fit @p cap. */
u32	mqtt_subscribe_frame(u8* out, u32 cap, u16 packet_id, const char* topic, bool unsubscribe);

/**
 * @brief Splits the first packet of @p buf.
 *
 * @param buf The received bytes.
 * @param len How many there are.
 * @param first Receives the first byte (type and flags).
 * @param body Receives a pointer to the bytes after the fixed header.
 * @param body_len Receives their count.
 * @param used Receives the bytes the packet takes in @p buf.
 * @return 1 when a whole packet is there, 0 when more bytes are needed, -1 when the remaining length is malformed.
 */
int	mqtt_packet_split(const u8* buf, u32 len, u8* first, const u8** body, u32* body_len, u32* used);

/**
 * @brief Whether @p topic matches the topic filter @p filter: `+` is one level, `#` (last) is the rest.
 *
 * A topic that starts with `$` is not matched by a filter that starts with a wildcard.
 */
bool	mqtt_topic_match(const char* filter, const char* topic);

#endif
