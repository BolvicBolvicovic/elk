/**
 * @file
 * @brief Modbus client transport: one request/reply exchange over TCP, UDP or a serial line.
 *
 * A client talks to an endpoint over the wire only; it shares nothing with the servers. It owns
 * its memory (a private arena), connects lazily, reconnects on the next call after a connection
 * error, and blocks with a deadline, or runs stepwise without blocking (client_begin() and
 * client_step()). One thread at a time per client.
 */
#ifndef CLIENT_H
#define CLIENT_H

#include "elk.h"
#include "os/os_serial.h"
#include "os/os_wait.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct client_options_t client_options_t;
typedef struct client_mqtt_t client_mqtt_t;
typedef struct client_sub_t client_sub_t;
typedef struct elk_mailbox_t mailbox_t;
typedef struct elk_client_t client_t;

/** @brief Client settings; strings are copied by client_new(). */
struct client_options_t
{
	elk_transport_t	transport;		/**< a network transport, ELK_TRANSPORT_RTU_DEVICE or ELK_TRANSPORT_ASCII_DEVICE */
	const char*	address;		/**< IP literal or host name (resolved at connect time); NULL = 127.0.0.1 */
	u16		port;		/**< 0 is 802 with TLS and invalid otherwise */
	const char*	path;		/**< serial transports */
	u32		baud;		/**< serial transports; 0 keeps the device's speed */
	u32		data_bits;	/**< serial transports: 7 or 8 */
	parity_t	parity;
	u32		stop_bits;	/**< serial transports: 1 or 2 */
	u32		timeout_ms;	/**< per attempt; 0 = 1000 */
	u32		retries;	/**< extra attempts after a timeout */
	u32		byte_timeout_ms; /**< stream carriers: longest gap between the bytes of a reply; 0 = off */
	bool		tls;		/**< TLS over TCP: ELK_TRANSPORT_TCP only, needs a build with TLS */
	const char*	tls_ca_file;	/**< PEM; NULL = the system trust store */
	const char*	tls_cert_file;	/**< PEM client certificate, or NULL */
	const char*	tls_key_file;	/**< PEM key; NULL = the key is in tls_cert_file */
	const char*	tls_server_name; /**< name to check and send as SNI; NULL = address */
	bool		tls_verify;	/**< check the server certificate */
	const char*	client_id;	/**< ELK_TRANSPORT_MQTT: the client id, 1 to 64 bytes; NULL = "elk-client" */
	bool		retain;		/**< ELK_TRANSPORT_MQTT: publishes set the retain flag */
	const char*	username;	/**< ELK_TRANSPORT_MQTT: user name of the CONNECT, 1 to 127 bytes; NULL = none */
	const char*	password;	/**< ELK_TRANSPORT_MQTT: password, 1 to 127 bytes; needs a user name; NULL = none */
	os_rs485_t	rs485;		/**< serial modes: RS-485 direction control; other modes reject anything but RS485_OFF */
};

/** @brief Subscriptions a client holds. */
enum
{
	CLIENT_SUBS_MAX = 8,
};

/** @brief One MQTT subscription: the filter, the type its payloads are read as and the mailbox they go to. */
struct client_sub_t
{
	char		filter[256];
	u8		type;		/**< elk_value_type_t */
	mailbox_t*	mb;		/**< NULL = the slot is free */
};

/** @brief The MQTT session of a client of ELK_TRANSPORT_MQTT (see client/client_mqtt.c); unused by the others. */
struct client_mqtt_t
{
	client_sub_t	subs[CLIENT_SUBS_MAX];
	bool	up;		/**< CONNACK arrived on this connection */
	u16	packet_id;	/**< last packet id used */
	u32	rx_len;		/**< bytes of an incomplete packet in `rx` */
	u8	rx[512];	/**< received bytes not yet taken as a packet */
	char	id[72];		/**< the client id */
	bool	retain;		/**< publishes set the retain flag */
	char	username[128];	/**< empty = none */
	char	password[128];
};

/**
 * @brief Creates a client; nothing is connected yet.
 *
 * With no client to own the message, a failure leaves its text per thread
 * (client_detached_error()).
 * @param options Settings.
 * @param out Receives the client, NULL on failure.
 * @return ELK_OK, ELK_ERR_INVALID, ELK_ERR_NOMEM or ELK_ERR_UNSUPPORTED.
 */
elk_result_t	client_new(const client_options_t* options, client_t** out);

/** @brief Closes the connection and releases the client's memory; NULL is ignored. */
void		client_free(client_t* c);

/** @brief Connects now (a no-op when connected); the text of a failure is client_error(). */
elk_result_t	client_connect(client_t* c);

/**
 * @brief Sends the PDU `req` (function code first) to `unit` and waits for the reply PDU.
 *
 * Reconnects first when needed and repeats a timed-out attempt `retries` times. Unit 0 on the
 * serial/RTU/ASCII modes is a broadcast: the frame is sent, nothing is awaited, *reply_len is 0.
 * On ELK_ERR_EXCEPTION the reply is still copied and client_exception() holds the code.
 */
elk_result_t	client_request(client_t* c, u8 unit, const u8* req, u32 req_len,
			       u8* reply, u32 reply_cap, u32* reply_len);

/**
 * @brief Starts a request without blocking; client_step() carries it out.
 *
 * Takes the same arguments (copied) and applies the same checks as client_request(); nothing is
 * connected or sent yet. One request at a time per client.
 * @return ELK_OK when started, ELK_ERR_INVALID for a bad request or one already in flight.
 */
elk_result_t	client_begin(client_t* c, u8 unit, const u8* req, u32 req_len);

/**
 * @brief Advances the request of client_begin() by what the carrier allows now; never blocks.
 *
 * Connects (a address name is resolved on the spot, which can block: use an IP literal when it
 * must not), handshakes TLS, sends, reads and retries after a timeout, exactly as
 * client_request() does. Call it again when the descriptor of client_wait_entry() is ready or
 * its deadline has passed. On ELK_OK the reply PDU is in `reply`; the other results are
 * those of client_request(). ELK_PENDING is the only one that leaves the request running.
 */
elk_result_t	client_step(client_t* c, u8* reply, u32 reply_cap, u32* reply_len);

/**
 * @brief What a pending request waits for: the descriptor and events, and the absolute time
 * (os_now_ms()) at which client_step() must be called anyway.
 *
 * Returns false when no request is in flight. The entry's fd is invalid when the request can
 * be stepped at once.
 */
bool		client_wait_entry(const client_t* c, os_wait_entry_t* entry, u64* deadline_ms);

/** @brief True while a request started by client_begin() has not finished. */
bool		client_busy(const client_t* c);

/** @brief Abandons the request in flight; a stream connection is closed so a late reply is not misread. */
void		client_cancel(client_t* c);

/** @brief The reply timeout of a call in milliseconds (the option, 1000 when it was 0). */
u32		client_timeout_ms(const client_t* c);

/**
 * @brief Reads the value an MQTT broker holds for @p topic: subscribes, takes the retained message the
 *        broker sends at once and unsubscribes.
 *
 * One exchange on a connection that stays open for the next call; it never waits for a later
 * publish. A PINGREQ sent behind the SUBSCRIBE tells that no retained message is held without
 * waiting for the timeout. Retries do not apply.
 * @param c The client.
 * @param topic The topic, 1 to 255 bytes, no wildcards.
 * @param payload Receives the payload of the retained message.
 * @param cap Size of @p payload.
 * @param len Receives its length.
 * @return ELK_OK, ELK_ERR_NO_VALUE (no retained message), ELK_ERR_INVALID (a bad topic, or a payload larger than @p cap),
 *         ELK_ERR_TIMEOUT, ELK_ERR_IO or ELK_ERR_FRAME.
 */
elk_result_t	client_mqtt_read(client_t* c, const char* topic, u8* payload, u32 cap, u32* len);

/**
 * @brief Publishes @p payload on @p topic (QoS 0, the retain flag of the options) and checks with a PINGREQ that the broker took it.
 * @return ELK_OK, ELK_ERR_INVALID, ELK_ERR_TIMEOUT, ELK_ERR_IO or ELK_ERR_FRAME.
 */
elk_result_t	client_mqtt_write(client_t* c, const char* topic, const u8* payload, u32 len);

/**
 * @brief Subscribes to a topic filter: the messages that match go to @p mb, their payloads read as @p type.
 *
 * Connects first when the session is down (and subscribes again to what was subscribed). The broker
 * sends the retained message of the filter at once, so it reaches @p mb before this returns.
 * Wildcards (`+`, `#`) are allowed. Subscribing again to the same filter and mailbox only changes the type.
 * @return ELK_OK, ELK_ERR_INVALID (a bad filter, too many subscriptions or clients feeding @p mb), ELK_ERR_IO
 *         (including a broker that refused), ELK_ERR_TIMEOUT or ELK_ERR_FRAME.
 */
elk_result_t	client_mqtt_subscribe(client_t* c, const char* filter, u8 type, mailbox_t* mb);

/** @brief Removes a subscription (the broker is told when no other subscription of the client has the filter). */
elk_result_t	client_mqtt_unsubscribe(client_t* c, const char* filter, mailbox_t* mb);

/**
 * @brief Takes the next packet off the stream before @p deadline_ms and delivers it: a PUBLISH goes to the
 *        mailboxes of the matching subscriptions. Connects again (and subscribes again) when the session is down.
 * @return ELK_OK (a packet was handled), ELK_ERR_TIMEOUT (none arrived; the connection stays), ELK_ERR_IO or ELK_ERR_FRAME.
 */
elk_result_t	client_mqtt_pump(client_t* c, u64 deadline_ms);

/** @brief Drops every subscription of the client that feeds @p mb, and the link between them. */
void		client_mqtt_forget_mailbox(client_t* c, mailbox_t* mb);

/** @brief Drops every subscription (the client is going away). */
void		client_mqtt_release(client_t* c);

/** @brief The transport the client was created with. */
elk_transport_t	client_transport(const client_t* c);

/** @brief The MQTT session of a client; only meaningful when client_transport() is ELK_TRANSPORT_MQTT. */
client_mqtt_t*	client_mqtt_state(client_t* c);

/**
 * @brief Sends every byte of @p data on the connected stream before @p deadline_ms (os_now_ms() time).
 *
 * The raw byte stream of a client that speaks something else than Modbus (MQTT): the connection is
 * made by client_connect(). A failure closes the connection and leaves its text in client_error().
 * @return ELK_OK, ELK_ERR_TIMEOUT or ELK_ERR_IO.
 */
elk_result_t	client_stream_send(client_t* c, const u8* data, u32 len, u64 deadline_ms);

/**
 * @brief Waits for at least one byte of the stream (at most @p cap) before @p deadline_ms.
 * @param c The client.
 * @param buf Receives the bytes.
 * @param cap Size of @p buf.
 * @param got Receives the byte count.
 * @param deadline_ms Absolute time (os_now_ms()) to give up at.
 * @return ELK_OK, ELK_ERR_TIMEOUT (nothing arrived; the connection stays) or ELK_ERR_IO (closed or failed, the connection is closed).
 */
elk_result_t	client_stream_recv(client_t* c, u8* buf, u32 cap, u32* got, u64 deadline_ms);

/** @brief Closes the stream; the next call connects again. */
void		client_stream_close(client_t* c);

/** @brief Text of the last failed call on this client; "" before the first failure. */
const char*	client_error(const client_t* c);

/** @brief Exception code of the last ELK_ERR_EXCEPTION. */
u8		client_exception(const client_t* c);

/** @brief Sets the text of client_error() for a failure detected above the transport. */
void		client_set_error(client_t* c, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

/** @brief Records the message on @p c (on the thread when NULL) and returns @p code, so a caller can `return client_fail(...)`. */
elk_result_t	client_fail(client_t* c, elk_result_t code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

/** @brief Text of the last client_new() or elk_probe() failure of the calling thread. */
const char*	client_detached_error(void);

/** @brief Sets the per-thread text read by client_detached_error(); "" clears it. */
void		client_detached_errorf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

#endif
