/**
 * @file
 * @brief The mailbox of the MQTT subscriptions of clients: a fixed ring of received messages.
 *
 * Clients push the messages their subscriptions match; the host takes them in order. Nothing
 * here is thread-safe: a mailbox and the clients that feed it are used from one thread at a time.
 */
#ifndef CLIENT_MAILBOX_H
#define CLIENT_MAILBOX_H

#include "client/client.h"
#include "vlib/arena.h"
#include "vlib/c_types.h"

typedef struct mailbox_msg_t mailbox_msg_t;
typedef struct elk_mailbox_t mailbox_t;

/** @brief Messages a mailbox holds; when it is full the oldest one is dropped. */
enum
{
	MAILBOX_MAX		= ELK_MAX_MAILBOX_MESSAGES,
	MAILBOX_PAYLOAD_MAX	= ELK_MAX_MESSAGE_TEXT,
	MAILBOX_CLIENTS_MAX	= ELK_MAX_MAILBOX_CLIENTS,
	MAILBOX_TOPIC_MAX	= ELK_MAX_MESSAGE_TOPIC,
};

/** @brief One received message, as the broker sent it: the topic, the raw payload and the type its subscription reads it as. */
struct mailbox_msg_t
{
	char	topic[MAILBOX_TOPIC_MAX];
	u8	payload[MAILBOX_PAYLOAD_MAX];
	u16	len;
	u8	type;		/**< elk_value_type_t of the subscription */
	u64	time_ms;	/**< os_now_ms() at arrival */
};

/**
 * @brief The ring and the clients that feed it.
 *
 * The tag is the public handle's (`elk_mailbox_t` in include/elk.h), so a handle is a mailbox
 * without a cast.
 */
struct elk_mailbox_t
{
	arena_t*	arena;		/**< holds this struct */
	mailbox_msg_t	ring[MAILBOX_MAX];
	u32		head;
	u32		count;
	u64		dropped;	/**< messages lost: ring full, or a payload above MAILBOX_PAYLOAD_MAX */
	client_t*	clients[MAILBOX_CLIENTS_MAX];
	u32		client_count;
};

/** @brief Creates an empty mailbox, or NULL when out of memory. */
mailbox_t*	mailbox_new(void);

/** @brief Frees the mailbox after forgetting it in the clients that feed it. */
void		mailbox_free(mailbox_t* mb);

/** @brief Appends a message, dropping the oldest when the ring is full; counts one that is too large. */
void		mailbox_push(mailbox_t* mb, const char* topic, const u8* payload, u32 len, u8 type, u64 time_ms);

/** @brief Takes the oldest message into @p out; false when the mailbox is empty. */
bool		mailbox_pop(mailbox_t* mb, mailbox_msg_t* out);

/** @brief Records that @p c feeds @p mb (once); false when MAILBOX_CLIENTS_MAX clients already do. */
bool		mailbox_attach(mailbox_t* mb, client_t* c);

/** @brief Forgets @p c in @p mb (it no longer feeds it). */
void		mailbox_detach(mailbox_t* mb, const client_t* c);

#endif
