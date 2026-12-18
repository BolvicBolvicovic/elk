/**
 * @file
 * @brief Public C API of elk for clients: open a connection to a server, read, write and subscribe by target.
 *
 * It is included by elk.h, so a program includes elk.h only. The types (elk_client_t, elk_client_options_t,
 * elk_target_t, ...) are declared in elk.h; the Modbus-only requests are in elk_protocols/modbus.h.
 */
#ifndef ELK_CLIENT_H
#define ELK_CLIENT_H

#include "elk.h"

#ifdef __cplusplus
extern "C" {
#endif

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
 * calls for the function codes beyond reading and writing values (elk_modbus_mask_write_register() and
 * the others) stay separate.
 *
 * Over MQTT (a client opened with ELK_TRANSPORT_MQTT) the target is the topic in the MQTT id (1 to 255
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
 * Over MQTT the value is published to the topic in the MQTT id (QoS 0, with the retain flag of the options' `retain`) as the text the
 * publisher uses (`true` or `false`, decimal digits, the shortest text that parses back for a float, the
 * text itself), and a PINGREQ behind the PUBLISH checks that the broker took it.
 *
 * @param client Client.
 * @param target Where to write, and the unit id to ask in `device`.
 * @param value What to write; its type is the type of @p target (a bool for a coil). With `target->count`
 *        above 1 an array of @c count values, written in one exchange (function code 15 or 16).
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

#ifdef __cplusplus
}
#endif

#endif
