/**
 * @file
 * @brief MQTT 3.1.1 broker adapter: the sessions of the clients of a stream medium (net_proto_t).
 *
 * The adapter of `net_tcp_stream` (see broker_server.h): the medium accepts the connections, reads
 * and writes, and the adapter speaks MQTT on each. It is `duplex`: a client is read while packets are
 * queued for it, because a broker's output may never run dry.
 *
 * With `websocket`, a connection whose first byte is `G` is an HTTP upgrade to WebSocket (util/websocket.h):
 * its MQTT packets travel in binary frames, any way they are cut, and each packet to the client is one
 * frame. A text frame, an unmasked frame or a request that is no upgrade (answered 400) ends it.
 *
 * A connection is a session. It must send CONNECT within `connect_timeout_ms` (10 s by default); any other first
 * packet, a second CONNECT, a packet a client may not send or a malformed packet closes the connection (3.1.1, 4.8). CONNECT is answered with
 * CONNACK: 1 for a protocol level other than 4, 2 for a client id that is longer than MQTT_ID_MAX
 * or a request for CleanSession=0 without an id, 4
 * when the broker has a login and the client's differs; the connection closes after a refusal. An
 * empty client id is given one. A client whose id is already connected takes its place: the older
 * session is closed. The will is kept and published as a PUBLISH of the client would be (it writes a
 * point, or is relayed and retained) when the connection ends without DISCONNECT, except when the broker
 * itself closes down. Keep-alive: a silence of 1.5 times the
 * client's keep-alive closes the connection (PINGREQ is answered with PINGRESP).
 *
 * With CleanSession=0 the session outlives the connection, in one of MQTT_BROKER_KEPT places (the oldest
 * gives way, and a restart forgets all): its filters, the packet ids of both directions, the publishes
 * that were not acknowledged, the messages of clients at QoS 1 and 2 that arrive meanwhile (up to
 * MQTT_BROKER_RELAY_MAX bytes) and which of its QoS 1 and 2 points changed (their latest value is sent).
 * A CONNECT with the same id resumes it (session-present 1): the unacknowledged publishes are sent again
 * with DUP and their id, then what is queued. CleanSession=1 with that id forgets it. To have a publish to
 * send again, at most MQTT_BROKER_UNACKED_MAX bytes of them are outstanding for such a session.
 *
 * SUBSCRIBE keeps up to MQTT_BROKER_FILTERS filters per session and grants the QoS asked for; a filter that
 * is not valid or does not fit gets 0x80.
 *
 * Outbound QoS: a publish goes to a session at the highest QoS of its matching filters, a message of a client
 * at no more than it was published with (`$SYS` topics at 0). At most MQTT_BROKER_INFLIGHT publishes of a
 * session wait for PUBACK, or for PUBREC and PUBCOMP; while they do, no publish is built for it (the points
 * keep their bits and relayed messages wait). Nothing is sent twice on one connection. A publish not acknowledged within MQTT_BROKER_ACK_S gives its place
 * back. An acknowledgement from a client that was never sent a QoS 1 or 2 publish closes it.
 *
 * Writes: a PUBLISH to the topic of a point (`prefix/topic`, found with device_mqtt_find()) writes it as
 * a Modbus client write of the same value would: the payload is read as text of the point's type
 * (mqtt_payload_parse()), the access hook of the device may veto, a not-writable, machine-driven or
 * out-of-range write is refused, then the point is written, the device's written hook and the on-write
 * actions of a mapped point run. The hooks see the write as an access with protocol MQTT. A publish at
 * another topic is relayed to the sessions whose filters match it, the publisher included (a topic
 * that starts with `$` is not relayed). With the retain flag, the message of a topic that is no point is also
 * kept (up to MQTT_BROKER_RETAINED topics; an empty payload forgets the topic) and sent with the retain flag
 * to whoever subscribes later; the flag of a publish at a point is ignored. MQTT 3.1.1 has no negative
 * acknowledgement, so a refused write is acknowledged like any other and only counted (`writes`) and
 * logged at DEBUG. QoS 1 is answered with PUBACK; QoS 2 with PUBREC, then PUBCOMP to the PUBREL (a repeated
 * PUBLISH of an id that waits for its PUBREL is not written twice; up to MQTT_BROKER_QOS2 ids at once).
 * The device faults of the written point are decided once per publish with the broker's rng, as a Modbus
 * request decides them: the write is always applied; `delay` postpones the acknowledgement, `error` and
 * `drop` suppress it, `corrupt` flips its last byte, and `restart` restarts the device once the
 * acknowledgement is built (a publish at QoS 0 has none, and restarts at once).
 *
 * Publishing: the broker serves the readable points of its devices that have an MQTT topic below a
 * device prefix, on the topic `prefix/topic` (device_mqtt_path(), no leading `/`, no broker root). It
 * owns one watch (device/watch.h) over the devices, in two arenas that take turns, and a table of the
 * published points built with it; both are built again when a device or a point was added. Each
 * session keeps three bitsets over that table: `subscribed` (the points its filters match),
 * `retained_due` (the current value is owed with RETAIN=1, after a SUBSCRIBE) and `live_due` (the
 * point changed). mqtt_broker_adapter_poll() runs the watch and only sets bits, so a slow client never
 * holds anything up; the packet of a bit is built when the medium asks for the session's next reply,
 * from the value the point has then, so a client that reads slowly gets the latest value of a point
 * and not every one it passed through. Only a session with a filter of QoS 1 or 2 matches a topic filter on that path, to find the QoS.
 *
 * The device faults are decided once per packet built, as the Modbus servers decide once per request:
 * `error`, `drop` and `sensor-disconnect` suppress the packet, `corrupt` flips its last byte,
 * `delay` holds it (and the packets behind it, so the order is kept), `restart` sends it and then
 * restarts the device.
 *
 * A relayed message waits in the session's `relay` buffer until the queue of packets is empty, taking turns
 * with the point publishes; one that does not fit is dropped and counted.
 *
 * The broker's own status topics (`$SYS/broker/...`: version, uptime, clients/connected, messages
 * received and sent, publish messages received and sent) go to the sessions whose
 * filters match them (a filter has to start with `$`: `#` does not match them): their value with the retain
 * flag after a SUBSCRIBE, then again every MQTT_BROKER_SYS_S seconds. Nothing publishes to them.
 *
 * One MQTT packet is one net_reply_t, so the link faults of the endpoint apply per packet. The
 * control packets wait in a linear buffer of MQTT_BROKER_CTRL_MAX bytes: a client that never reads
 * them is closed. Session storage is the caller's (an array of mqtt_session_t); nothing allocates.
 */
#ifndef MQTT_BROKER_ADAPTER_H
#define MQTT_BROKER_ADAPTER_H

#include "device/device.h"
#include "device/watch.h"
#include "mqtt/mqtt_write.h"
#include "net/net_proto.h"
#include "net/net_obs.h"
#include "util/mqtt5.h"
#include "util/mqtt_wire.h"
#include "util/rng.h"
#include "util/websocket.h"
#include "vlib/arena.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct mqtt_broker_options_t mqtt_broker_options_t;
typedef struct mqtt_published_t mqtt_published_t;
typedef struct mqtt_retained_t mqtt_retained_t;
typedef struct mqtt_inflight_t mqtt_inflight_t;
typedef struct mqtt_kept_t mqtt_kept_t;
typedef struct mqtt_session_t mqtt_session_t;
typedef struct mqtt_broker_adapter_t mqtt_broker_adapter_t;

/** @brief Limits of the broker. */
enum
{
	MQTT_BROKER_SESSIONS	= 32,	/**< clients at once (at most NET_STREAM_MAX_CONNECTIONS) */
	MQTT_BROKER_RX_MAX	= 1024,	/**< bytes of one packet from a client; a larger one closes the connection */
	MQTT_BROKER_MESSAGE_MAX	= MQTT_BROKER_RX_MAX + 16,	/**< bytes of a message as the broker keeps it (util/mqtt5.h) */
	MQTT_BROKER_TX_MAX	= 4096,	/**< bytes of the packets queued for one client */
	MQTT_BROKER_CTRL_MAX	= 512,	/**< bytes of control packets (CONNACK, SUBACK, PUBACK, PINGRESP) a client may leave unread */
	MQTT_BROKER_FILTERS	= 16,	/**< topic filters of one session */
	MQTT_BROKER_SUBSCRIBE_MAX = 64,	/**< filters in one SUBSCRIBE (a longer one closes the connection) */
	MQTT_BROKER_CONNECT_S	= 10,	/**< default of `connect_timeout_ms`, in seconds */
	MQTT_BROKER_LOGIN_MAX	= MQTT_CREDENTIAL_MAX + 1,	/**< user name or password plus the NUL */
	MQTT_BROKER_POINTS_MAX	= 4096,	/**< published points (the rest are not served, with a WARN) */
	MQTT_BROKER_BIT_WORDS	= MQTT_BROKER_POINTS_MAX / 32,	/**< u32 words of one bitset over the points */
	MQTT_BROKER_PAYLOAD_MAX	= 256,	/**< longest payload of a publish */
	MQTT_BROKER_FRAME_MAX	= 5 + 2 + MQTT_TOPIC_MAX + 2 + 1 + MQTT_BROKER_PAYLOAD_MAX,	/**< longest PUBLISH built */
	MQTT_BROKER_POLL_MS	= 100,	/**< longest wait while a client has a subscription */
	MQTT_BROKER_QOS2	= 8,	/**< QoS 2 publishes of one session between PUBREC and PUBREL */
	MQTT_BROKER_ACKS	= 8,	/**< acknowledgements of one session a delay fault holds back */
	MQTT_BROKER_INFLIGHT	= 16,	/**< QoS 1 and 2 publishes of one client that wait for their acknowledgement */
	MQTT_BROKER_ACK_S	= 20,	/**< an unacknowledged publish gives its place back after this */
	MQTT_BROKER_KEPT	= 16,	/**< sessions kept for clients that are away (the oldest gives way) */
	MQTT_BROKER_UNACKED_MAX	= 4096,	/**< bytes of the unacknowledged publishes of a session that outlives its connection */
	MQTT_BROKER_RELAY_MAX	= 4096,	/**< bytes of relayed messages waiting for one client */
	MQTT_BROKER_SYS_S	= 10,	/**< seconds between two refreshes of the `$SYS` topics */
	MQTT_BROKER_SYS_COUNT	= 7,	/**< `$SYS` topics (at most 32: one bit each) */
	MQTT_BROKER_RETAINED	= 32,	/**< retained messages of topics that are no point (at most 32: one bit per slot) */
};

/** @brief What a connection speaks under MQTT. */
enum
{
	MQTT_UNDER_UNKNOWN,	/**< WebSocket is allowed and nothing was received yet */
	MQTT_UNDER_NOTHING,	/**< MQTT straight on the stream */
	MQTT_UNDER_UPGRADE,	/**< the upgrade request is being received */
	MQTT_UNDER_WEBSOCKET,
};

/** @brief What the broker is set up with. */
struct mqtt_broker_options_t
{
	const char*	username;	/**< the login a client must give (1 to 127 bytes); NULL = anonymous; copied by init */
	const char*	password;	/**< its password; needs a user name; NULL = none; copied by init */
	device_t* const* devices;	/**< the devices served (the context's table, which may still grow); NULL = none */
	const u32*	device_count;
	u32		seed;		/**< dice of the device fault decisions; 0 = fixed default */
	u32		connect_timeout_ms;	/**< a connection that has not sent CONNECT by then is closed; 0 = MQTT_BROKER_CONNECT_S */
	net_obs_t*	obs;		/**< metrics and frame hooks; NULL = none */
	bool		websocket;	/**< a connection that starts with an HTTP upgrade speaks MQTT over WebSocket */
};

/** @brief A publish to a client that waits for its acknowledgement. */
struct mqtt_inflight_t
{
	u16	id;
	u8	await;		/**< MQTT_PUBACK, MQTT_PUBREC or MQTT_PUBCOMP */
	u64	expires_ms;
};

/** @brief The session of a client that asked to keep it (CleanSession=0) and is away. */
struct mqtt_kept_t
{
	bool		used;
	u64		order;		/**< when it was saved, to pick the oldest */
	char		client_id[MQTT_ID_MAX + 1];
	u32		filter_count;
	char		filters[MQTT_BROKER_FILTERS][MQTT_TOPIC_MAX + 1];
	u8		filter_qos[MQTT_BROKER_FILTERS];
	u8		filter_opts[MQTT_BROKER_FILTERS];	/**< MQTT 5 subscription options */
	u64		expires_ms;	/**< when the session ends; 0 = never */
	u64		will_due_ms;	/**< when the delayed will is published */
	u32		will_len;	/**< bytes of a delayed will in `will`; 0 = none */
	u8		will_qos;
	u8		will[MQTT_BROKER_MESSAGE_MAX];
	u32		qos2_count;
	u16		qos2_ids[MQTT_BROKER_QOS2];
	u16		last_id;
	u32		inflight_count;
	mqtt_inflight_t	inflight[MQTT_BROKER_INFLIGHT];
	u32		unacked_len;
	u8		unacked[MQTT_BROKER_UNACKED_MAX];
	u32		relay_len;	/**< QoS 1 and 2 messages that arrived meanwhile */
	u8		relay[MQTT_BROKER_RELAY_MAX];
	u32		watched[MQTT_BROKER_BIT_WORDS];	/**< points its QoS 1 and 2 filters match */
	u32		live_due[MQTT_BROKER_BIT_WORDS];	/**< of them, those that changed */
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
	u32		will_len;	/**< bytes of the will in `will`; 0 = none */
	u32		rx_len;
	u32		tx_len;		/**< bytes queued in `tx` */
	u32		tx_sent;	/**< bytes of the first packet already written */
	u32		filter_count;
	u8		under;		/**< MQTT_UNDER_* */
	bool		ws_in_frame;	/**< the payload of a frame is being received */
	u8		ws_opcode;	/**< of that frame */
	u8		ws_mask[4];
	u8		ws_mask_at;
	u64		ws_left;	/**< bytes of its payload still to come */
	u32		ws_head_len;	/**< bytes of an incomplete frame header in `ws_head` */
	u8		ws_head[WEBSOCKET_HEADER_MAX];
	u32		ws_control_len;
	u8		ws_control[WEBSOCKET_CONTROL_MAX];	/**< the payload of a ping or close */
	u32		http_len;	/**< bytes of the upgrade answer at the head of `tx` */
	u32		upgrade_len;	/**< bytes of the upgrade request in `relay` (nothing is relayed before CONNECT) */
	bool		persistent;	/**< the session is kept when the connection ends (3.1.1: CleanSession=0) */
	bool		v5;		/**< the client speaks MQTT 5 */
	u32		expiry_s;	/**< how long a kept session lives; UINT32_MAX = until it is forgotten */
	u32		will_delay_s;
	u32		max_packet;	/**< largest packet the client takes; 0 = any */
	u16		receive_max;	/**< publishes of QoS 1 and 2 it takes at once */
	u8		filter_opts[MQTT_BROKER_FILTERS];	/**< MQTT 5 subscription options of each filter */
	u32		unacked_len;	/**< bytes in `unacked` */
	u32		resend_off;	/**< a resumed session: the next publish of `unacked` to send again */
	u32		resend_end;	/**< and where those of the old connection end */
	u32		inflight_count;	/**< publishes in `inflight` */
	u16		last_id;	/**< packet id of the last QoS 1 or 2 publish to this client; 0 = none yet */
	u8		will_qos;	/**< QoS of the will */
	u8		filter_qos[MQTT_BROKER_FILTERS];	/**< granted QoS of each filter */
	mqtt_inflight_t	inflight[MQTT_BROKER_INFLIGHT];	/**< publishes to this client that are not acknowledged */
	u32		qos2_count;	/**< ids in `qos2_ids` */
	u32		ack_count;	/**< acknowledgements in `acks` */
	u16		qos2_ids[MQTT_BROKER_QOS2];	/**< QoS 2 publishes written, waiting for their PUBREL */
	struct
	{
		u8	frame[5];	/**< the acknowledgement, built */
		u8	len;
		u64	due_ms;		/**< not queued before this */
	} acks[MQTT_BROKER_ACKS];	/**< acknowledgements a delay fault holds back */
	u32		publish_len;	/**< bytes of the publish at the head of `tx` (0 = the head is a control packet) */
	u64		tx_due_ms;	/**< the publish at the head is not written before this (delay fault) */
	u32		stored_due;	/**< retained messages of the store this session is owed, one bit per slot */
	u32		sys_retained;	/**< `$SYS` topics owed with the retain flag, one bit each */
	u32		sys_live;	/**< `$SYS` topics owed as a refresh */
	u32		relay_len;	/**< bytes of the messages in `relay` */
	bool		relay_turn;	/**< a relayed message goes before the next point publish */
	u32		scan;		/**< where the next search for a due point starts, so none starves */
	u32		subscribed[MQTT_BROKER_BIT_WORDS];	/**< the points the filters match */
	u32		retained_due[MQTT_BROKER_BIT_WORDS];	/**< points whose current value is owed as retained */
	u32		live_due[MQTT_BROKER_BIT_WORDS];	/**< points that changed since they were sent */
	u8		rx[MQTT_BROKER_RX_MAX];
	u8		tx[MQTT_BROKER_TX_MAX];
	char		filters[MQTT_BROKER_FILTERS][MQTT_TOPIC_MAX + 1];
	u8		will[MQTT_BROKER_MESSAGE_MAX];	/**< the will, as a message is kept */
	u8		relay[MQTT_BROKER_RELAY_MAX];	/**< PUBLISH packets of other clients, one after the other */
	u8		unacked[MQTT_BROKER_UNACKED_MAX];	/**< the unacknowledged PUBLISH packets (`persistent` only) */
};

/** @brief A retained message of a topic that is no point: the PUBLISH packet it is sent as. */
struct mqtt_retained_t
{
	u32	len;	/**< 0 = the slot is free */
	u8	qos;	/**< QoS it was published with */
	u8	frame[MQTT_BROKER_MESSAGE_MAX];
};

/** @brief One published point: where its value lives; its topic is device_mqtt_path() of its device's prefix and its own topic. */
struct mqtt_published_t
{
	device_t*	dev;
	u32		index;		/**< index of the point in `dev->points` */
};

/** @brief The broker: the login, the sessions (one per slot of the medium), the watch and the counters. */
struct mqtt_broker_adapter_t
{
	mqtt_broker_options_t	options;
	char			username[MQTT_BROKER_LOGIN_MAX];	/**< empty = anonymous */
	char			password[MQTT_BROKER_LOGIN_MAX];
	mqtt_session_t*		sessions;	/**< `session_count` entries, caller-owned, slot i of the medium is sessions[i] */
	u32			session_count;
	bool			closing;	/**< the broker is closing: no wills are published */
	mqtt_retained_t*	stored;		/**< MQTT_BROKER_RETAINED slots, caller-owned; NULL = nothing is retained */
	mqtt_kept_t*		kept;		/**< MQTT_BROKER_KEPT slots, caller-owned; NULL = CleanSession=0 is refused */
	u64			kept_order;	/**< sessions saved so far */
	u32			anonymous_ids;	/**< ids given to clients that sent none */
	u64			connects;	/**< CONNECTs accepted */
	u64			refused;	/**< CONNECTs answered with a refusal */
	u64			takeovers;	/**< sessions closed because their client id connected again */
	u64			publishes_in;	/**< PUBLISH packets received */
	u64			writes[MQTT_WRITE_COUNT];	/**< PUBLISH packets by result */
	u64			packets[2][16];	/**< control packets by direction (0 received, 1 sent) and type (the high nibble of the first byte) */
	u64			acks_dropped;	/**< acknowledgements a device fault suppressed, or that found the hold full */
	u64			publishes_out;	/**< PUBLISH packets built for a client (retained ones included) */
	u64			retained_out;	/**< of them, those with RETAIN=1 (sent after a SUBSCRIBE) */
	u64			dropped_fault;	/**< publishes a device fault suppressed */
	u64			delayed;	/**< publishes a delay fault held */
	u64			stored_dropped;	/**< retained messages of a new topic that found the store full */
	u64			relayed;	/**< messages of clients queued for a subscriber */
	u64			relay_dropped;	/**< messages that did not fit a subscriber's relay buffer */
	rng_t			rng;
	u64			started_ms;	/**< the first poll, for the uptime */
	u64			sys_next_ms;	/**< when the `$SYS` topics are refreshed next */
	u64			last_poll_ms;	/**< the millisecond of the last poll */
	arena_t*		arena[2];	/**< the watch and the table live in these, in turn */
	u32			side;		/**< index of the arena that holds `watch` */
	watch_t*		watch;		/**< over the devices, NULL until the first poll that has some */
	mqtt_published_t*	points;		/**< the published points, in device then point order */
	u32			point_count;
	u32*			point_of;	/**< per point of each watched device (from `device_base`): its index in `points`, or MQTT_BROKER_POINTS_MAX */
	u32*			device_base;	/**< per watched device: where its points start in `point_of` */
};

/** @brief Prepares the broker over @p sessions (@p count entries, zeroed or not); false when the login is too long or a password has no user name. */
bool	mqtt_broker_adapter_init(mqtt_broker_adapter_t* broker, const mqtt_broker_options_t* options,
				 mqtt_session_t* sessions, u32 count);

/**
 * @brief Installs the broker as the protocol section of @p obs: `/metrics` then shows `elk_mqtt_sessions`,
 *        `elk_mqtt_packets_total{type,direction}`, `elk_mqtt_publishes_total{direction}`,
 *        `elk_mqtt_writes_total{result}` and `elk_mqtt_suppressed_total{reason}`. @p broker must outlive @p obs.
 */
void	mqtt_broker_attach_metrics(net_obs_t* obs, const mqtt_broker_adapter_t* broker);

/** @brief Releases the watch and its table; idempotent. */
void	mqtt_broker_adapter_close(mqtt_broker_adapter_t* broker);

/**
 * @brief Samples the devices as of @p now_ms and marks the points that changed as due for every session
 *        subscribed to them (building the watch first, or again after a device or point was added).
 *        It builds nothing and never blocks: the packets are built when the medium asks for them.
 */
void	mqtt_broker_adapter_poll(mqtt_broker_adapter_t* broker, u64 now_ms);

/** @brief True while some session has a topic filter (then the server polls at least every MQTT_BROKER_POLL_MS). */
bool	mqtt_broker_adapter_subscribed(const mqtt_broker_adapter_t* broker);

/** @brief Milliseconds until a delayed will or the end of a kept session is due; -1 = nothing waits. */
int	mqtt_broker_adapter_wait_ms(const mqtt_broker_adapter_t* broker, u64 now_ms);

/** @brief The adapter's operations for net_stream_init(); its `actx` is the mqtt_broker_adapter_t. */
const net_proto_t*	mqtt_broker_adapter_proto(void);

#endif
