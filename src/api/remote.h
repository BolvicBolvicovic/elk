/**
 * @file
 * @brief Remotes of a context: real PLCs elk is the master of, driven without ever blocking.
 *
 * Point actions and machines queue requests through remote_ops_t; this module sends them one at
 * a time per remote with the stepwise client, from the context's own frame loop (elk_step(), or
 * the wait of a lone endpoint through net_wait_hook_t), and delivers the replies into points and variables. Nothing here allocates
 * after remote_hub_add().
 */
#ifndef API_REMOTE_H
#define API_REMOTE_H

#include "client/client.h"
#include "device/remote.h"
#include "mqtt/mqtt.h"
#include "net/net_obs.h"
#include "util/health.h"
#include "vlib/arena.h"

typedef struct remote_request_t remote_request_t;
typedef struct remote_t remote_t;
typedef struct remote_hub_t remote_hub_t;

/** @brief Requests a remote holds waiting behind the one in flight; more are dropped. */
enum
{
	REMOTE_QUEUE_MAX = ELK_MAX_REMOTE_QUEUE,
	REMOTE_ERROR_MAX = 256,
};

/** @brief One queued or in-flight request. */
struct remote_request_t
{
	bool		write;
	u8		unit;
	u8		space;		/**< of the remote point */
	value_type_t	type;		/**< reads: how the registers of the reply are decoded */
	word_order_t	order;
	byte_order_t	byte_order;
	u8		pdu_len;
	u8		pdu[14];	/**< FC 16 of 4 registers is the longest: 1 + 2 + 2 + 1 + 8 */
	remote_dest_t	dest;		/**< reads */
	bool		forward;	/**< a forwarded request of a gateway device */
	remote_forward_t* fwd;		/**< its slot: request sent as is, reply stored there; NULL once cancelled */
};

/** @brief One remote: its client, queue and state. A remote is a Modbus master link
 *        (`client`) or an MQTT publisher (`pub`, `mqtt` set, no client and no queue). */
struct remote_t
{
	char		name[REMOTE_NAME_MAX];	/**< empty once removed */
	bool		removed;	/**< remote_hub_remove() took it: the slot stays so that the other indices hold */
	client_t*	client;
	bool		mqtt;		/**< an MQTT publisher: pump() steps pub.out, no requests */
	mqtt_publisher_t pub;		/**< mqtt only */
	u8		unit;		/**< default unit id */
	char		endpoint[ELK_MAX_REMOTE_ADDRESS];	/**< e.g. "tcp 127.0.0.1:502", for people */
	remote_request_t queue[REMOTE_QUEUE_MAX];
	u32		head;
	u32		count;
	remote_request_t current;
	bool		busy;
	bool		ok;		/**< the last request got a reply */
	bool		ever;		/**< a reply has arrived at least once */
	bool		down_logged;
	bool		drop_logged;
	bool		deliver_logged;
	u64		last_ok_ms;
	u64		sent;
	u64		replied;	/**< replies without an exception */
	u64		failed;		/**< timeouts, I/O errors, malformed replies and exceptions */
	u64		dropped;	/**< requests refused because the queue was full */
	char		error[REMOTE_ERROR_MAX];	/**< why the last request failed; "" otherwise */
	health_track_t	health;		/**< what remote_health() last saw */
};

/** @brief The remotes of one context and the ops devices call. */
struct remote_hub_t
{
	remote_t*	remotes[REMOTE_MAX];
	u32		count;
	remote_t*	spare[REMOTE_MAX];	/**< remotes that left the table, taken again by the next add (the arena cannot free them) */
	u32		spare_count;
	remote_ops_t	ops;
	const health_sink_t* health_sink;	/**< where the state changes of the remotes go, or NULL */
};

/** @brief Prepares an empty hub whose ops operate on itself. */
/** @brief Bytes one remote takes in a context arena, for sizing a build. */
u32		remote_hub_arena_bytes(void);

void		remote_hub_init(remote_hub_t* hub);

/** @brief The error text of remote_hub_add*() for out of memory; compare it by address to tell it from the invalid ones. */
extern const char	REMOTE_NOMEM_TEXT[];

/**
 * @brief Adds a remote that owns `client` (freed by remote_hub_close()).
 *
 * @return NULL or a static error text (bad name, duplicate, too many, out of memory); on failure
 *         the caller still owns `client`.
 */
const char*	remote_hub_add(remote_hub_t* hub, arena_t* arena, const char* name, client_t* client,
			       u8 unit, const char* endpoint);

/**
 * @brief Adds an MQTT publisher remote: it connects to the broker at `host:port` and publishes
 *        the MQTT-registered points of `devices` (see mqtt/mqtt.h).
 *
 * `devices`/`device_count` are borrowed pointers into the context, read on every pump (the
 * context may still grow them). Requests are never queued on such a remote.
 *
 * @p tls (NULL or `enabled` false = plain TCP) is read here only; its files are loaded now.
 *
 * @return NULL or a static error text (bad name, duplicate, too many, unresolvable host or
 *         unusable TLS settings, out of memory).
 */
const char*	remote_hub_add_mqtt(remote_hub_t* hub, arena_t* arena, const char* name,
				    const char* host, u16 port, u32 seed, bool retain,
				    const char* username, const char* password, const elk_tls_options_t* tls,
				    device_t* const* devices, const u32* device_count,
				    const char* endpoint);

/**
 * @brief The state of the link now, noted in its tracker: UP while the last request got a reply (an
 *        MQTT publisher: while the broker accepted the session), DOWN once a request failed (or the
 *        broker connection was lost or refused), STARTING before either.
 *
 * @p detail (of @p cap bytes) receives why it is down, "" otherwise.
 */
elk_state_t	remote_health(remote_t* r, u64 now_ms, char* detail, u32 cap);

/** @brief Index of the remote called `name`, or REMOTE_MAX. */
u32		remote_hub_find(const remote_hub_t* hub, const char* name);

/**
 * @brief Removes the remote `index`: closes it, answers its waiting forwarded requests with an
 *        exception and forgets its name.
 *
 * The other remotes keep their indices (devices, machines and actions hold them), so the slot
 * stays until the remotes after it are gone; then the count shrinks. The caller checks that no
 * device uses the remote.
 */
void		remote_hub_remove(remote_hub_t* hub, u32 index);

/** @brief Drops the queued reads that would store into `dev` and the reply of the one in flight. */
void		remote_hub_forget_device(remote_hub_t* hub, const device_t* dev);

/** @brief Number of remotes that were not removed. */
u32		remote_hub_live(const remote_hub_t* hub);

/** @brief The `n`th remote that was not removed, or NULL. */
remote_t*	remote_hub_nth(const remote_hub_t* hub, u32 n);

/** @brief Closes and forgets the remotes from index `count` on: gives back what a rejected config load added; the caller pops the arena they live in. */
void		remote_hub_truncate(remote_hub_t* hub, u32 count);

/** @brief Steps every remote without blocking: starts queued requests, completes finished ones. */
void		remote_hub_pump(remote_hub_t* hub, u64 now_ms);

/**
 * @brief Pumps, then appends the descriptors the remotes wait on to `out` (at most `cap`) and
 *        lowers `*timeout_ms` (negative = none yet) to their next deadline; returns how many.
 */
u32		remote_hub_gather(remote_hub_t* hub, os_wait_entry_t* out, u32 cap, u64 now_ms, int* timeout_ms);

/** @brief The hook a lone endpoint's wait calls (elk_step()). */
net_wait_hook_t	remote_hub_wait_hook(remote_hub_t* hub);

/** @brief Closes every client. */
void		remote_hub_close(remote_hub_t* hub);

#endif
