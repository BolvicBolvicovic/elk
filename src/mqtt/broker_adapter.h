/**
 * @file
 * @brief MQTT 3.1.1 broker adapter: the sessions of the clients of a stream medium (net_proto_t).
 *
 * The adapter of `net_tcp_stream` (see broker_server.h): the medium accepts the connections, reads
 * and writes, and the adapter speaks MQTT on each. It is `duplex`: a client is read while packets are
 * queued for it, because a broker's output may never run dry.
 *
 * A connection is a session. It must send CONNECT within `connect_timeout_ms` (10 s by default); any other first
 * packet, a second CONNECT, a packet this broker does not take (QoS 2, acknowledgements of packets
 * it never sent) or a malformed packet closes the connection (3.1.1, 4.8). CONNECT is answered with
 * CONNACK: 1 for a protocol level other than 4, 2 for a client id that is longer than MQTT_ID_MAX
 * or a request for CleanSession=0 (only clean sessions exist, so session-present is always 0), 4
 * when the broker has a login and the client's differs; the connection closes after a refusal. An
 * empty client id is given one. A client whose id is already connected takes its place: the older
 * session is closed. The will is parsed and ignored. Keep-alive: a silence of 1.5 times the
 * client's keep-alive closes the connection (PINGREQ is answered with PINGRESP).
 *
 * SUBSCRIBE keeps up to MQTT_BROKER_FILTERS filters per session and grants QoS 0; a filter that is
 * not valid or does not fit gets 0x80. A PUBLISH is counted, and acknowledged with PUBACK at QoS 1;
 * nothing is delivered or written yet.
 *
 * One MQTT packet is one net_reply_t, so the link faults of the endpoint apply per packet. The
 * control packets wait in a linear buffer of MQTT_BROKER_CTRL_MAX bytes: a client that never reads
 * them is closed. Session storage is the caller's (an array of mqtt_session_t); nothing allocates.
 */
#ifndef MQTT_BROKER_ADAPTER_H
#define MQTT_BROKER_ADAPTER_H

#include "net/net_proto.h"
#include "net/net_obs.h"
#include "util/mqtt_wire.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct mqtt_broker_options_t mqtt_broker_options_t;
typedef struct mqtt_session_t mqtt_session_t;
typedef struct mqtt_broker_adapter_t mqtt_broker_adapter_t;

/** @brief Limits of the broker. */
enum
{
	MQTT_BROKER_SESSIONS	= 32,	/**< clients at once (at most NET_STREAM_MAX_CONNECTIONS) */
	MQTT_BROKER_RX_MAX	= 1024,	/**< bytes of one packet from a client; a larger one closes the connection */
	MQTT_BROKER_TX_MAX	= 4096,	/**< bytes of the packets queued for one client */
	MQTT_BROKER_CTRL_MAX	= 512,	/**< bytes of control packets (CONNACK, SUBACK, PUBACK, PINGRESP) a client may leave unread */
	MQTT_BROKER_FILTERS	= 16,	/**< topic filters of one session */
	MQTT_BROKER_SUBSCRIBE_MAX = 64,	/**< filters in one SUBSCRIBE (a longer one closes the connection) */
	MQTT_BROKER_CONNECT_S	= 10,	/**< default of `connect_timeout_ms`, in seconds */
	MQTT_BROKER_LOGIN_MAX	= MQTT_CREDENTIAL_MAX + 1,	/**< user name or password plus the NUL */
};

/** @brief What the broker is set up with. */
struct mqtt_broker_options_t
{
	const char*	username;	/**< the login a client must give (1 to 127 bytes); NULL = anonymous; copied by init */
	const char*	password;	/**< its password; needs a user name; NULL = none; copied by init */
	u32		connect_timeout_ms;	/**< a connection that has not sent CONNECT by then is closed; 0 = MQTT_BROKER_CONNECT_S */
	net_obs_t*	obs;		/**< metrics and frame hooks; NULL = none */
};

/** @brief One client connection: the adapter's state of a slot of the medium. */
struct mqtt_session_t
{
	bool		up;		/**< CONNECT accepted */
	bool		close_req;	/**< the medium closes the connection now */
	bool		close_after_tx;	/**< the medium closes it once the queue is sent (a refused CONNECT) */
	net_close_reason_t close_reason;
	u64		opened_ms;
	u64		last_rx_ms;
	u64		keepalive_ms;	/**< 1.5 times the client's keep-alive; 0 = none */
	char		client_id[MQTT_ID_MAX + 1];
	u32		rx_len;
	u32		tx_len;		/**< bytes queued in `tx` */
	u32		tx_sent;	/**< bytes of the first packet already written */
	u32		filter_count;
	u8		rx[MQTT_BROKER_RX_MAX];
	u8		tx[MQTT_BROKER_TX_MAX];
	char		filters[MQTT_BROKER_FILTERS][MQTT_TOPIC_MAX + 1];
};

/** @brief The broker: the login, the sessions (one per slot of the medium) and the counters. */
struct mqtt_broker_adapter_t
{
	mqtt_broker_options_t	options;
	char			username[MQTT_BROKER_LOGIN_MAX];	/**< empty = anonymous */
	char			password[MQTT_BROKER_LOGIN_MAX];
	mqtt_session_t*		sessions;	/**< `session_count` entries, caller-owned, slot i of the medium is sessions[i] */
	u32			session_count;
	u32			anonymous_ids;	/**< ids given to clients that sent none */
	u64			connects;	/**< CONNECTs accepted */
	u64			refused;	/**< CONNECTs answered with a refusal */
	u64			takeovers;	/**< sessions closed because their client id connected again */
	u64			publishes_in;	/**< PUBLISH packets received */
};

/** @brief Prepares the broker over @p sessions (@p count entries, zeroed or not); false when the login is too long or a password has no user name. */
bool	mqtt_broker_adapter_init(mqtt_broker_adapter_t* broker, const mqtt_broker_options_t* options,
				 mqtt_session_t* sessions, u32 count);

/** @brief The adapter's operations for net_stream_init(); its `actx` is the mqtt_broker_adapter_t. */
const net_proto_t*	mqtt_broker_adapter_proto(void);

#endif
