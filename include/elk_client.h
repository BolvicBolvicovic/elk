/**
 * @file
 * @brief Public C API of elk for clients: open a connection to a server, read, write and subscribe by target.
 *
 * It is included by elk.h, so a program includes elk.h only. It defines the types of the client calls
 * (elk_target_t, elk_message_t, elk_mailbox_t) and declares the mailbox. Only the types elk.h itself
 * needs stay there: elk_client_t and elk_target_t (forward declarations) and elk_client_options_t, which
 * elk_remote_t holds by value. The Modbus-only requests are in elk_protocols/modbus.h.
 */
#ifndef ELK_CLIENT_H
#define ELK_CLIENT_H

#include "elk.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @name Types
 * @{
 */

/** @brief A mailbox that collects the messages of MQTT subscriptions, see elk_mailbox_create(). */
typedef struct elk_mailbox_t elk_mailbox_t;
typedef struct elk_message_t elk_message_t;

/** @brief Limits of the mailbox and of its messages. */
enum
{
	ELK_MAX_MAILBOX_MESSAGES   = 64,	/**< messages a mailbox holds before it drops the oldest */
	ELK_MAX_MAILBOX_CLIENTS    = 4,		/**< clients that feed one mailbox */
	ELK_MAX_MESSAGE_TOPIC      = 256,	/**< bytes of the topic of a mailbox message, with the NUL */
	ELK_MAX_MESSAGE_TEXT       = 256,	/**< bytes of a string payload of a mailbox message, with the NUL */
};

/**
 * @brief One message taken from a mailbox: the topic it came on and its value.
 *
 * A string payload is in `text`, and `value.text` is NULL, so the struct does not point into itself
 * and can be copied.
 */
struct elk_message_t
{
	char		topic[ELK_MAX_MESSAGE_TOPIC];	/**< the topic the message was published on, as the broker sent it */
	elk_value_t	value;		/**< the payload read as the type of the subscription; a string payload is in `text` (and `value.text` is NULL) */
	char		text[ELK_MAX_MESSAGE_TEXT];	/**< the bytes of a string payload (and nothing else) */
	uint64_t	time_ms;	/**< when the message arrived, in elk_now_ms() time */
};

/**
 * @brief Where a value lives on a server and how it is encoded: what elk_client_read() and
 *        elk_client_write() address.
 *
 * It is the part of a point a client needs and nothing of what makes a point simulate (no range,
 * ramp, hooks or limits): the ids (the same elk_id_t as a point and a device) and the
 * encoding of the value. Over the Modbus transports the ELK_PROTOCOL_MODBUS id is the table and the first address;
 * over MQTT the ELK_PROTOCOL_MQTT id is the topic. The transport of the client says which id is used, so the same
 * target works with elk_client_read() and elk_client_write() whatever the protocol. Zero-initialise it
 * and set what you need: a zeroed target has no id, which the calls refuse. Every option is zero by default, so
 * the simple case stays short; `count` and the orders are where a caller gets specific.
 */
struct elk_target_t
{
	elk_id_t		ids[ELK_PROTOCOL_COUNT];	/**< the table and address (ELK_MODBUS_POINT()) or the topic (ELK_MQTT()) of the value */
	elk_id_t		device;		/**< the server's device: ELK_MODBUS_UNIT() is the unit id to ask, 1-255 in the MBAP modes
						     and 1-247 in the RTU and ASCII modes (0 broadcasts there, and only writes make sense).
						     elk_client_read() and elk_client_write() need it over Modbus and ignore it over
						     MQTT; a remote without it uses its own device */
	elk_value_type_t	type;		/**< how the value is encoded, as for elk_point_t; for a bit table
						     (ELK_MODBUS_COIL, ELK_MODBUS_DISCRETE) it is ignored and the value is an
						     ELK_TYPE_BOOL; over MQTT it is the type the payload is read
						     as */
	elk_word_order_t	word_order;	/**< 32- and 64-bit register types only (Modbus) */
	elk_byte_order_t	byte_order;	/**< swaps the bytes of every register (Modbus) */
	uint32_t		length;		/**< ELK_TYPE_STRING: registers, 1 to 123 (Modbus) */
	uint32_t		count;		/**< how many consecutive values: 0 is 1 (Modbus only, never a string). elk_client_read()
						     and elk_client_write() take an array of @c count values; with ELK_TYPE_U16
						     that is a block of raw registers, with ELK_TYPE_BOOL a block of bits. At
						     most 2000 bits or 125 registers a read, 1968 bits or 123 registers a
						     write */
};

/** @} */

/**
 * @name Connection
 * @{
 */

/**
 * @brief Creates a Modbus client (master) for one endpoint.
 *
 * A client is independent of every elk_t and endpoint: it only talks to an endpoint over the
 * wire, so it may live in the same process as the endpoint it queries, on another thread. It owns
 * its memory (released by elk_client_close()) and connects lazily on the first call, and again
 * on the first call after a connection error. A client may be used from any thread, but only one
 * thread at a time; use one client per thread to talk in parallel. A host name is resolved at
 * connect time, which blocks for as long as the resolver takes. The library's logging (elk_set_log_sink()) stays process-wide.
 *
 * @param options Settings; strings are copied.
 * @param out Receives the client, or NULL on failure.
 * @return ELK_OK, ELK_ERR_INVALID for invalid options (unknown or endpoint-only mode, a host
 *         that is not an IP address, no port, a bad serial line), ELK_ERR_UNSUPPORTED for TLS or
 *         serial lines on a platform without them, or ELK_ERR_NOMEM. With no client yet to own
 *         the message it is kept per thread, like the one of elk_modbus_probe():
 *         elk_last_error(NULL).
 */
ELK_API elk_result_t	elk_client_open(const elk_client_options_t* options,
						   elk_client_t** out);

/**
 * @brief Closes the connection and frees the client.
 * @param client Client to close; NULL is ignored.
 */
ELK_API void		elk_client_close(elk_client_t* client);

/**
 * @brief Message of the most recent failed call on a client.
 *
 * Every failing call overwrites it; a successful call leaves it unchanged. The pointer stays valid
 * until the next failing call on @p client or elk_client_close().
 *
 * @param client Client.
 * @return The message, "" if nothing failed yet.
 */
ELK_API const char*	elk_client_last_error(const elk_client_t* client);

/**
 * @brief Connects now instead of at the first call.
 *
 * Useful to find out early that the endpoint is not there. A no-op when already connected.
 *
 * @param client Client.
 * @return ELK_OK, ELK_ERR_INVALID (NULL client) or ELK_ERR_IO (refused, unreachable,
 *         serial device missing or busy). The message is in elk_client_last_error().
 */
ELK_API elk_result_t	elk_client_connect(elk_client_t* client);

/** @} */

/**
 * @name Reading, writing and subscribing
 * @{
 */

/**
 * @brief Reads the value a server currently holds for a target: one exchange.
 *
 * Over the Modbus transports a coil or discrete input is read with function code 01 or 02 and is an
 * ELK_TYPE_BOOL; holding and input registers with 03 or 04, decoded the way elk_modbus_registers_to_value()
 * does with the type, orders and length of the target (see the table at elk_point_t). It never waits
 * for the value to change and never polls: it returns what the server holds now.
 *
 * With `target->count` above 1 it reads that many values from consecutive addresses in one exchange
 * and @p out is an array of @c count values: ELK_TYPE_BOOL gives a block of bits, ELK_TYPE_U16 a block of
 * raw registers (the orders still apply), another number type a block of 2- or 4-register values. The
 * calls for the function codes beyond reading and writing values (elk_modbus_request() with ELK_MODBUS_REQUEST_MASK_WRITE_REGISTER and
 * the others) stay separate.
 *
 * Over MQTT (a client opened with ELK_FRAMING_MQTT) the target is the topic in the MQTT id (1 to 255
 * bytes, no wildcards) and the type the payload is read as, and the read returns the retained message
 * of the topic: it subscribes, takes the retained message the broker sends at once and unsubscribes. A
 * PINGREQ behind the SUBSCRIBE tells at once that none is held, which is ELK_ERR_NO_VALUE; the read
 * never waits for a later publish (see elk_client_subscribe() for every message of a topic over time).
 * The payload is the text the publisher writes: `true` or `false` (also `1` and `0`) for ELK_TYPE_BOOL, a
 * decimal number for the numeric types, the bytes as they are for ELK_TYPE_STRING; one that is not a value
 * of the type is ELK_ERR_FRAME. The connection stays open for the next call; `device` is not used.
 *
 * @param client Client.
 * @param target What to read, and the unit id to ask in `device`.
 * @param out Receives the type and the value, or an array of `target->count` of them; for a string set @c out->text and @c out->text_capacity first (2 * length + 1 bytes hold any text).
 * @return ELK_OK; ELK_ERR_NO_VALUE when an MQTT topic holds no retained message; ELK_ERR_INVALID for a
 *         NULL argument, a target with no Modbus table (or no MQTT topic), a type that has no register
 *         encoding, a bad string length, an address that runs past 65535 or a text buffer that is too
 *         small; ELK_ERR_FRAME for an MQTT payload that is not a value of the type; otherwise an error as
 *         for elk_modbus_request() (ELK_ERR_TIMEOUT or ELK_ERR_IO for a broker).
 */
ELK_API elk_result_t	elk_client_read(elk_client_t* client, const elk_target_t* target,
					   elk_value_t* out);

/**
 * @brief Writes a value to a target on a server: one exchange.
 *
 * A coil is written with function code 05 and takes an ELK_TYPE_BOOL value; a holding register or
 * register group with 06 (one register) or 16 (32- and 64-bit numbers, strings), after encoding the
 * value as elk_modbus_value_to_registers() does. The value must be of the type of the target: nothing is
 * converted, so there is no silent loss. The discrete and input tables are read-only.
 *
 * Over MQTT the value is published to the topic in the MQTT id (at the options' `qos`, with the retain flag of their `retain`) as the text the
 * publisher uses (`true` or `false`, decimal digits, the shortest text that parses back for a float, the
 * text itself), and a PINGREQ behind the PUBLISH checks that the broker took it.
 *
 * @param client Client.
 * @param target Where to write, and the unit id to ask in `device`.
 * @param value What to write; its type is the type of @p target (a bool for a coil). With `target->count`
 *        above 1 an array of @c count values, written in one exchange (function code 0F or 10).
 * @return ELK_OK; ELK_ERR_INVALID for a NULL argument, a target that cannot be written, a value of
 *         another type or text that does not fit; otherwise an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_client_write(elk_client_t* client, const elk_target_t* target,
					    const elk_value_t* value);

/**
 * @brief Subscribes a client to a topic: every message of the topic goes into a mailbox, over time.
 *
 * The agnostic way to follow a value that a server pushes (a read returns one value, see
 * elk_client_read(); a subscription is every value, as they come). Over MQTT the MQTT id of the target is the
 * topic filter (`+` and `#` allowed) and `target->type` the type the payloads are read as (as for
 * elk_client_read(); a message that is not a value of the type is dropped and counted). The broker
 * sends the retained message of the filter at once, so it is in the mailbox when this returns. Messages
 * arrive while the host calls elk_mailbox_receive() (or another call of the client). The subscription
 * is made again when the connection was lost and the client connects again. A client holds 8
 * subscriptions. Modbus has no subscriptions: a Modbus client gets ELK_ERR_INVALID.
 *
 * @param client A client opened with ELK_TRANSPORT_MQTT.
 * @param target The topic filter in the MQTT id and the type of the payloads.
 * @param mailbox Where the messages go.
 * @return ELK_OK; ELK_ERR_INVALID for a NULL argument, a client that does not speak MQTT, a bad filter or type, too
 *         many subscriptions, or too many clients feeding @p mailbox; ELK_ERR_IO (also a broker that refused),
 *         ELK_ERR_TIMEOUT or ELK_ERR_FRAME for the broker. The message is in elk_client_last_error().
 */
ELK_API elk_result_t	elk_client_subscribe(elk_client_t* client, const elk_target_t* target,
						elk_mailbox_t* mailbox);

/** @brief Ends a subscription made with the same filter and mailbox; the broker is told when nothing else of the client uses the filter. */
ELK_API elk_result_t	elk_client_unsubscribe(elk_client_t* client, const elk_target_t* target,
						  elk_mailbox_t* mailbox);

/** @} */

/**
 * @name Mailboxes
 * @{
 */

/**
 * @brief Creates a mailbox: a queue of received messages that subscriptions of clients feed.
 *
 * Like a mail box, one mailbox takes the messages of many topics and of up to ELK_MAX_MAILBOX_CLIENTS clients, in the order
 * they arrive. It holds ELK_MAX_MAILBOX_MESSAGES messages: when it is full the oldest one is dropped (elk_mailbox_dropped()
 * counts them), so a host that does not keep up sees the latest values. Not thread-safe: use a mailbox
 * and the clients that feed it from one thread at a time.
 *
 * @param out Receives the mailbox, or NULL on failure.
 * @return ELK_OK or ELK_ERR_NOMEM.
 */
ELK_API elk_result_t	elk_mailbox_create(elk_mailbox_t** out);

/** @brief Destroys a mailbox; the clients that fed it forget their subscriptions into it. NULL is allowed. */
ELK_API void		elk_mailbox_destroy(elk_mailbox_t* mailbox);

/**
 * @brief Takes the oldest message out of a mailbox, waiting for one to arrive when it is empty.
 *
 * The wait reads the clients that feed the mailbox (a lost connection is made again). With timeout 0 it
 * only takes what already arrived.
 *
 * @param mailbox The mailbox.
 * @param timeout_ms How long to wait for a message; 0 does not wait.
 * @param out Receives the message.
 * @return ELK_OK; ELK_ERR_TIMEOUT when none arrived in time; ELK_ERR_INVALID for a NULL argument or a mailbox
 *         that nothing feeds; ELK_ERR_IO or ELK_ERR_FRAME when the connection failed (the text is in
 *         elk_client_last_error() of the client).
 */
ELK_API elk_result_t	elk_mailbox_receive(elk_mailbox_t* mailbox, uint32_t timeout_ms, elk_message_t* out);

/** @brief Messages the mailbox lost: dropped because it was full, or a payload above 256 bytes or not a value of its type. */
ELK_API uint64_t	elk_mailbox_dropped(const elk_mailbox_t* mailbox);

/** @} */

#ifdef __cplusplus
}
#endif

#endif
