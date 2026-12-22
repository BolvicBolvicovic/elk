/**
 * @file
 * @brief MQTT 3.1.1 publisher: one connection to a broker, publishing the MQTT-registered
 *        points of its devices on change.
 *
 * Every publish goes to `<address>:<port>/<device prefix>/<point topic>`: the root is the
 * broker address and port the publisher was created with, the device prefix is the device's
 * `(id (mqtt "/prefix"))` and the point topic its `(mqtt "/topic")`, joined with one `/`.
 *
 * The adapter of a `net_tcp_out_t` medium (net_out_proto_t): the medium opens the connection,
 * retries with backoff and decides the link faults; the adapter speaks MQTT. On every (re)connect
 * it sends CONNECT with the client id it was given; a CONNACK with a zero return code marks the
 * session up and makes the next poll report every point (publish all on connect). A change the
 * medium's queue has no room for stays changed in the watch, and the publisher polls again as soon
 * as the queue drained, so no change is lost to a full queue. Points publish
 * where their `mqtt_topic` says, below the topic prefix of their device, at `options.qos` with the decoded
 * value as the payload; points without a topic and devices without a prefix are not published.
 *
 * At QoS 1 and 2 at most MQTT_PUB_INFLIGHT publishes wait for PUBACK, or for PUBREC and PUBCOMP; further
 * changes stay in the watch until a place is free. A publish is not sent twice: a new connection publishes
 * every point again. One not acknowledged within MQTT_PUB_ACK_S gives its place back.
 *
 * The device faults are decided once per publish, like a Modbus request decides them once per
 * request: the protocol-neutral `error` fault (its `code` has no meaning here, MQTT 3.1.1 has no
 * per-message error) suppresses the publish, as do `drop` and `sensor-disconnect`; `restart`
 * publishes and then restarts the device; `delay` holds the publish (each one on its own, up to
 * MQTT_PUB_HELD_MAX at once, sent when its delay is over; a change that finds the hold full stays
 * changed in the watch until there is room); `corrupt` flips the last payload byte. Keep-alive: a PINGREQ every MQTT_PUB_KEEPALIVE_S of silence, and a PINGRESP that is
 * more than MQTT_PUB_PONG_TIMEOUT_S late drops the connection (the medium reconnects), as does a CONNACK more than
 * MQTT_PUB_CONNACK_TIMEOUT_S late.
 *
 * The watch is built at the first tick that has devices and built again, in the publisher's own two
 * arenas taking turns, when a device or a point was added since: late points are published too,
 * and what was already reported is kept. Nothing else allocates after mqtt_publisher_init();
 * everything runs inside a step with the context lock held and never blocks.
 */
#ifndef MQTT_PUBLISHER_H
#define MQTT_PUBLISHER_H

#include "device/device.h"
#include "device/remote.h"
#include "device/watch.h"
#include "net/net_tcp_out.h"
#include "util/mqtt_wire.h"
#include "vlib/arena.h"
#include "util/rng.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct mqtt_publisher_options_t mqtt_publisher_options_t;
typedef struct mqtt_publisher_t mqtt_publisher_t;
typedef struct mqtt_pub_read_t mqtt_pub_read_t;

/** @brief Limits and defaults of the publisher. */
enum
{
	MQTT_PUB_RX_MAX		= 1024,	/**< bytes of broker packets buffered before a violation */
	MQTT_PUB_FRAME_MAX	= 768,	/**< longest frame built: topic, payload and header */
	MQTT_PUB_KEEPALIVE_S	= 60,	/**< PINGREQ after this much silence */
	MQTT_PUB_CONNACK_TIMEOUT_S = 10,	/**< a CONNACK later than this drops the connection */
	MQTT_PUB_PONG_TIMEOUT_S	= 10,	/**< a PINGRESP later than this drops the connection */
	MQTT_PUB_CLIENT_ID_MAX	= 64,	/**< client id of the CONNECT (the remote name) plus the NUL */
	MQTT_PUB_CREDENTIAL_MAX	= 128,	/**< user name or password of the CONNECT plus the NUL */
	MQTT_PUB_ROOT_MAX	= 280,	/**< topic root "address:port" of every publish plus the NUL */
	MQTT_PUB_TOPIC_MAX	= MQTT_PUB_ROOT_MAX + DEVICE_MQTT_PATH_MAX,	/**< full topic: root, `/`, path, NUL */
	MQTT_PUB_READS		= 8,	/**< topics remote reads follow */
	MQTT_PUB_WAITING	= 4,	/**< destinations of one topic that wait for its value */
	MQTT_PUB_VALUE_MAX	= 64,	/**< longest payload a remote read takes */
	MQTT_PUB_COMMAND_BYTES	= 2048,	/**< bytes of the remote writes that wait to be sent */
	MQTT_PUB_HELD_MAX	= 16,	/**< publishes a delay fault holds at once */
	MQTT_PUB_HELD_BYTES	= 4096,	/**< bytes of the held publishes */
	MQTT_PUB_INFLIGHT	= 16,	/**< QoS 1 and 2 publishes that wait for their acknowledgement, the held ones included */
	MQTT_PUB_ACK_S		= 20,	/**< an unacknowledged publish gives its place back after this */
};

/** @brief What the publisher publishes; the device list is borrowed and read on every tick. */
struct mqtt_publisher_options_t
{
	device_t* const*	devices;	/**< the context's device table (it may still grow) */
	const u32*		device_count;
	bool			retain;		/**< set the retain flag of every publish */
	const char*		username;	/**< CONNECT user name (1 to 127 bytes); NULL = none; copied by init */
	const char*		password;	/**< CONNECT password; needs a user name; NULL = none; copied by init */
	const char*		will_topic;	/**< last will topic; NULL = none; copied by init */
	const char*		will_message;	/**< its payload; NULL = empty; copied by init */
	bool			will_retain;	/**< retain flag of the will */
	u8			qos;		/**< QoS of the publishes, 0 to 2 */
	bool			subscribe;	/**< take commands: a publish at `<topic>/set` writes the point */
	const elk_tls_options_t* tls;		/**< NULL or `enabled` false = plain TCP; else TLS as for a client (the CA, client certificate, server name and `insecure`); read by init only */
	u32			seed;		/**< dice of the device fault decisions; 0 = fixed default */
	net_obs_t*		obs;		/**< metrics, frame hook, link faults; NULL = none */
};

/** @brief A topic remote reads follow: its last payload, and who waits for it. */
struct mqtt_pub_read_t
{
	char		topic[MQTT_TOPIC_MAX + 1];
	bool		subscribed;	/**< on this connection */
	bool		have;		/**< `value` holds the last message */
	u32		len;
	u8		value[MQTT_PUB_VALUE_MAX];
	u32		waiting;	/**< destinations in `dest` */
	remote_dest_t	dest[MQTT_PUB_WAITING];
	bool		bit[MQTT_PUB_WAITING];	/**< the destination takes a boolean, else a number */
};

/**
 * @brief One publisher: the outbound medium plus the MQTT state.
 *
 * Caller-owned, stable address between mqtt_publisher_init and mqtt_publisher_close. A publisher
 * publishes every device of `options.devices` that has a topic prefix, including devices and
 * points added after it connected.
 */
struct mqtt_publisher_t
{
	mqtt_publisher_options_t options;
	arena_t*	watch_arena[2];		/**< the watch and the one it replaces live in these, in turn */
	u32		watch_side;		/**< index of the arena holding `watch` */
	net_tcp_out_t	out;			/**< the medium; step it with net_tcp_out_step(, 0) */
	rng_t		rng;
	char		client_id[MQTT_PUB_CLIENT_ID_MAX];
	char		username[MQTT_PUB_CREDENTIAL_MAX];	/**< empty = none */
	char		password[MQTT_PUB_CREDENTIAL_MAX];
	char		will_topic[MQTT_TOPIC_MAX + 1];	/**< empty = no will */
	char		will_message[MQTT_WILL_MESSAGE_MAX + 1];
	char		root[MQTT_PUB_ROOT_MAX];	/**< "<address>:<port>", the head of every topic */
	watch_t*	watch;			/**< created on the first tick that has devices */
	u8		rx[MQTT_PUB_RX_MAX];	/**< broker bytes up to the end of the current packet */
	u32		rx_len;
	u32		rx_skip;		/**< bytes left of a packet too long to hold */
	bool		session_up;		/**< a CONNACK with return code 0 arrived */
	u64		connack_deadline_ms;	/**< drop the connection if no CONNACK arrived by then */
	bool		close_req;		/**< the adapter asks the medium to drop the connection */
	bool		awaiting_pong;
	u64		ping_at_ms;		/**< send the next PINGREQ then (0 = on the next tick) */
	u64		pong_deadline_ms;
	bool		backlog;		/**< the last poll left changes the queue had no room for */
	u32		held;			/**< publishes held by a delay fault, in decision order */
	u32		held_bytes;		/**< bytes of them in `held_tx` */
	u64		held_due_ms[MQTT_PUB_HELD_MAX];	/**< when each one is sent */
	u32		held_len[MQTT_PUB_HELD_MAX];
	u8		held_tx[MQTT_PUB_HELD_BYTES];	/**< the held frames, back to back */
	u32		inflight_count;		/**< publishes in `inflight` */
	u16		last_id;		/**< packet id of the last QoS 1 or 2 publish */
	struct
	{
		u16	id;
		u8	await;			/**< MQTT_PUBACK, MQTT_PUBREC or MQTT_PUBCOMP */
		u64	expires_ms;
	} inflight[MQTT_PUB_INFLIGHT];		/**< publishes that are not acknowledged */
	u32		read_count;		/**< topics in `reads` */
	mqtt_pub_read_t	reads[MQTT_PUB_READS];
	u32		command_len;		/**< bytes of the writes in `commands` */
	u8		commands[MQTT_PUB_COMMAND_BYTES];	/**< PUBLISH packets of remote writes, back to back */
	u64		published;		/**< frames the broker accepted from us (queued) */
	u64		dropped_fault;		/**< publishes a device fault suppressed */
	u64		dropped_full;		/**< publishes that could not be built (a topic too long) */
};

/**
 * @brief Prepares the publisher and resolves @p host once (which may block; the steps never do).
 *
 * Nothing is sent before the first step of the medium. Returns false when the host does not
 * resolve or the TLS settings do not load (a WARN says which).
 */
bool	mqtt_publisher_init(mqtt_publisher_t* pub,
			    const mqtt_publisher_options_t* options,
			    const char* host, u16 port, const char* client_id);

/** @brief Queues one publish of a remote write, sent once the session is up; false when the queue is full. */
bool	mqtt_publisher_write(mqtt_publisher_t* pub, const char* topic, const u8* payload, u32 len);

/**
 * @brief Has the value of @p topic stored in @p dest (a boolean when @p bit): the last message seen, or the
 *        next one (the first read subscribes, which brings the retained message). False when there is no room.
 */
bool	mqtt_publisher_read(mqtt_publisher_t* pub, const char* topic, const remote_dest_t* dest, bool bit);

/** @brief Takes one read that has its value: where it goes and what it is; false when none is ready. */
bool	mqtt_publisher_next_value(mqtt_publisher_t* pub, remote_dest_t* dest, val_t* value);

/** @brief Drops the reads that would store into @p dev. */
void	mqtt_publisher_forget_device(mqtt_publisher_t* pub, const device_t* dev);

/** @brief Closes the connection; idempotent. */
void	mqtt_publisher_close(mqtt_publisher_t* pub);

/** @brief True while a CONNACK with return code 0 is in force (publishes are accepted). */
bool	mqtt_publisher_up(const mqtt_publisher_t* pub);

/** @brief True once a CONNACK with return code 0 has arrived on this or an earlier connection. */
bool	mqtt_publisher_ever_connected(const mqtt_publisher_t* pub);

/** @brief The connection is up (any state of the MQTT handshake), for `ok`-style reporting. */
bool	mqtt_publisher_link_up(const mqtt_publisher_t* pub);

#endif
