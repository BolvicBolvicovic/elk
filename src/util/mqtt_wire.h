/**
 * @file
 * @brief MQTT 3.1.1 wire helpers shared by the publisher, the client and a server: packet builders
 *        and parsers of both directions, topic and filter rules, and the text of a value (no state,
 *        no I/O).
 *
 * Every parser works on the body of one packet that mqtt_packet_split() cut out, checks each length
 * against the bytes it has and never reads past them. The strings of a parsed packet point into that
 * body (they are not NUL-terminated and stay valid while the body does). A parser returns false for
 * a malformed packet, which a server answers by closing the connection (3.1.1, 4.8).
 */
#ifndef MQTT_WIRE_H
#define MQTT_WIRE_H

#include "elk.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct mqtt_connect_t mqtt_connect_t;
typedef struct mqtt_publish_t mqtt_publish_t;
typedef struct mqtt_subscribe_t mqtt_subscribe_t;
typedef struct mqtt_filter_t mqtt_filter_t;

/** @brief MQTT control packet types (the high nibble of the fixed header) and the flags used. */
enum
{
	MQTT_CONNECT	= 0x10,
	MQTT_CONNACK	= 0x20,
	MQTT_PUBLISH	= 0x30,
	MQTT_PUBACK	= 0x40,
	MQTT_PUBREC	= 0x50,
	MQTT_PUBREL	= 0x62,		/**< with its reserved flags (0b0010) */
	MQTT_PUBCOMP	= 0x70,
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
	MQTT_WILL_MESSAGE_MAX = 128,	/**< longest will message elk sends */
	MQTT_CONNECT_MAX = 768,		/**< bytes that hold any CONNECT elk builds */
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
 * A @p will_topic (NULL or empty = no will) is published by the broker with @p will_message (NULL = empty),
 * with the retain flag when @p will_retain, if the connection ends without DISCONNECT.
 */
u32	mqtt_connect_frame(u8* out, u32 cap, const char* client_id, const char* username, const char* password,
			   u16 keepalive_s, const char* will_topic, const char* will_message, bool will_retain);

/** @brief Why a will cannot go into a CONNECT, or NULL: a message without a topic, a topic that is no topic name, or a message above MQTT_WILL_MESSAGE_MAX bytes. */
const char*	mqtt_will_error(const char* topic, const char* message);

/**
 * @brief Why a user name and password cannot go into a CONNECT, or NULL: more than MQTT_CREDENTIAL_MAX bytes, or a
 *        password with no user name. NULL or empty means not sent.
 */
const char*	mqtt_login_error(const char* username, const char* password);

/** @brief The reason of a CONNACK return code 1 to 5 as text ("unknown" for any other). */
const char*	mqtt_connack_text(u8 code);

/** @brief Builds a QoS 0 PUBLISH, with the retain flag set when @p retain; returns its length, or 0 when it does not fit @p cap. */
u32	mqtt_publish_frame(u8* out, u32 cap, const char* topic, const u8* payload, u32 payload_len, bool retain);

/**
 * @brief Raises a QoS 0 PUBLISH of @p len bytes in @p frame to @p qos (1 or 2) with @p packet_id; returns the new
 *        length (2 bytes more), or @p len for a @p qos of 0, or 0 when it is no such PUBLISH or does not fit @p cap.
 */
u32	mqtt_publish_set_qos(u8* frame, u32 len, u32 cap, u8 qos, u16 packet_id);

/** @brief Writes the packet id of a PUBLISH of QoS 1 or 2; does nothing for any other frame. */
void	mqtt_publish_set_id(u8* frame, u32 len, u16 packet_id);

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

/** @brief A parsed CONNECT: every field is checked against the flags that announce it. */
struct mqtt_connect_t
{
	u8	level;			/**< protocol level; 4 is MQTT 3.1.1, 5 is MQTT 5 (the server decides on the others) */
	const u8*	props;		/**< level 5: the properties of the CONNECT (unchecked: mqtt5_properties_ok()) */
	u32	props_len;
	const u8*	will_props;	/**< level 5: the properties of the will (unchecked) */
	u32	will_props_len;
	bool	clean_session;
	u16	keepalive_s;		/**< 0 = no keep-alive check */
	const u8*	client_id;
	u32	client_id_len;		/**< may be empty */
	bool	has_will;
	bool	will_retain;
	u8	will_qos;		/**< 0 to 2 */
	const u8*	will_topic;
	u32	will_topic_len;
	const u8*	will_message;
	u32	will_message_len;
	bool	has_username;
	const u8*	username;
	u32	username_len;
	bool	has_password;		/**< only with a user name */
	const u8*	password;
	u32	password_len;
};

/** @brief A parsed PUBLISH. */
struct mqtt_publish_t
{
	u8	qos;			/**< 0 to 2 */
	bool	retain;
	bool	dup;			/**< only with QoS 1 or 2 */
	const u8*	topic;
	u32	topic_len;		/**< 1 or more bytes, no wildcard (see mqtt_topic_name_ok()) */
	u16	packet_id;		/**< nonzero for QoS 1 and 2, else 0 */
	const u8* payload;
	u32	payload_len;
};

/**
 * @brief A parsed SUBSCRIBE or UNSUBSCRIBE: its packet id and the list of filters, walked with
 *        mqtt_filter_next().
 *
 * The list is checked whole by the parser (at least one entry, every string inside the packet, a
 * valid requested QoS), so walking it cannot fail. The filters themselves are not checked for
 * wildcard use: that is mqtt_filter_ok(), whose failure a server answers per filter (SUBACK 0x80).
 */
struct mqtt_subscribe_t
{
	u16		packet_id;	/**< nonzero */
	bool		unsubscribe;
	const u8*	list;
	u32		list_len;
	u32		count;		/**< entries in the list, at least 1 */
};

/** @brief One entry of a subscribe list. */
struct mqtt_filter_t
{
	const u8*	filter;
	u32	filter_len;
	u8	qos;			/**< requested QoS, 0 to 2; 0 for an UNSUBSCRIBE */
};

/** @brief Parses the body of a CONNECT (first byte MQTT_CONNECT); false when malformed. */
bool	mqtt_parse_connect(u8 first, const u8* body, u32 len, mqtt_connect_t* out);

/** @brief Parses the body of a PUBLISH (@p first carries QoS, DUP and RETAIN); false when malformed. */
bool	mqtt_parse_publish(u8 first, const u8* body, u32 len, mqtt_publish_t* out);

/** @brief Parses the body of a SUBSCRIBE (first byte MQTT_SUBSCRIBE) or UNSUBSCRIBE (MQTT_UNSUBSCRIBE); false when malformed. */
bool	mqtt_parse_subscribe(u8 first, const u8* body, u32 len, mqtt_subscribe_t* out);

/** @brief Parses the body of an acknowledgement that is only a packet id (PUBACK, PUBREC, PUBREL, PUBCOMP, UNSUBACK): @p first must be exactly @p type; false when malformed or the id is 0. */
bool	mqtt_parse_ack(u8 first, u8 type, const u8* body, u32 len, u16* packet_id);

/** @brief Gives the entry at @p *offset (start at 0) and moves past it; false at the end of the list. */
bool	mqtt_filter_next(const mqtt_subscribe_t* sub, u32* offset, mqtt_filter_t* out);

/** @brief Builds a CONNACK; returns its length (4), or 0 when it does not fit @p cap. */
u32	mqtt_connack_frame(u8* out, u32 cap, bool session_present, u8 code);

/** @brief Builds a SUBACK for @p count return codes (0 to 2 granted QoS, 0x80 failure); returns its length, or 0 when it does not fit @p cap. */
u32	mqtt_suback_frame(u8* out, u32 cap, u16 packet_id, const u8* codes, u32 count);

/** @brief Builds an UNSUBACK; returns its length (4), or 0 when it does not fit @p cap. */
u32	mqtt_unsuback_frame(u8* out, u32 cap, u16 packet_id);

/** @brief Builds a PUBACK, PUBREC, PUBREL or PUBCOMP (@p type is MQTT_PUBACK, ...); returns its length (4), or 0 when it does not fit @p cap. */
u32	mqtt_puback_frame(u8* out, u32 cap, u8 type, u16 packet_id);

/** @brief Builds a PINGRESP; returns its length (2), or 0 when it does not fit @p cap. */
u32	mqtt_pingresp_frame(u8* out, u32 cap);

/**
 * @brief Whether the @p n bytes at @p topic are a topic name a PUBLISH may carry: 1 to MQTT_TOPIC_MAX
 *        bytes, valid UTF-8, no NUL and no wildcard.
 */
bool	mqtt_topic_name_ok(const char* topic, u32 n);

/**
 * @brief Whether the @p n bytes at @p filter are a topic filter: 1 to MQTT_TOPIC_MAX bytes, valid
 *        UTF-8, no NUL, `#` only as the whole last level and `+` only as a whole level.
 */
bool	mqtt_filter_ok(const char* filter, u32 n);

/** @brief The reason mqtt_payload_parse() gives when a text value does not fit `value->text_capacity`. */
extern const char	mqtt_payload_no_room[];

/**
 * @brief Parses the payload of a message as a value of @p type, the text rules of the MQTT client.
 *
 * A bool is `true`, `false`, `1` or `0`; an integer is decimal digits with an optional `-` that
 * fit the type; a float is what `strtod` takes (the whole payload); a string is the payload bytes,
 * copied with a NUL into `value->text` of `value->text_capacity` bytes. A number or bool payload
 * is 1 to 63 bytes.
 *
 * @return NULL on success (`value->type` is set), else a static reason that starts with a verb
 *         ("is not a bool ...") for a sentence "the payload <reason>"; mqtt_payload_no_room when a string
 *         does not fit.
 */
const char*	mqtt_payload_parse(elk_value_type_t type, const u8* payload, u32 n, elk_value_t* value);

#endif
