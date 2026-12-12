/**
 * @file
 * @brief The mailbox of the MQTT subscriptions of clients (see client/mailbox.h).
 */
#include "client/mailbox.h"
#include "vlib/arena.h"
#include <string.h>

mailbox_t*
mailbox_new(void)
{
	arena_t*	arena = ARENA_ALLOC();
	mailbox_t*	mb = arena ? ARENA_PUSH_ARRAY_ALIGNED(arena, mailbox_t, 1, 16) : NULL;

	if (!mb)
	{
		if (arena)
			arena_release(arena);
		return NULL;
	}
	memset(mb, 0, sizeof(*mb));
	mb->arena = arena;
	return mb;
}

void
mailbox_free(mailbox_t* mb)
{
	if (!mb)
		return;
	while (mb->client_count > 0)
		client_mqtt_forget_mailbox(mb->clients[0], mb);
	arena_release(mb->arena);	/* the mailbox lives in its own arena */
}

void
mailbox_push(mailbox_t* mb, const char* topic, const u8* payload, u32 len, u8 type, u64 time_ms)
{
	mailbox_msg_t*	m;

	if (len > MAILBOX_PAYLOAD_MAX ||
	    strlen(topic) >= MAILBOX_TOPIC_MAX)
	{
		mb->dropped++;
		return;
	}
	if (mb->count == MAILBOX_MAX)
	{
		mb->head = (mb->head + 1) % MAILBOX_MAX;	/* drop the oldest */
		mb->count--;
		mb->dropped++;
	}
	m = &mb->ring[(mb->head + mb->count) % MAILBOX_MAX];
	memcpy(m->topic, topic, strlen(topic) + 1);
	memcpy(m->payload, payload, len);
	m->len     = (u16)len;
	m->type    = type;
	m->time_ms = time_ms;
	mb->count++;
}

bool
mailbox_pop(mailbox_t* mb, mailbox_msg_t* out)
{
	if (mb->count == 0)
		return false;
	*out     = mb->ring[mb->head];
	mb->head = (mb->head + 1) % MAILBOX_MAX;
	mb->count--;
	return true;
}

bool
mailbox_attach(mailbox_t* mb, client_t* c)
{
	for (u32 i = 0; i < mb->client_count; i++)
	{
		if (mb->clients[i] == c)
			return true;
	}
	if (mb->client_count == MAILBOX_CLIENTS_MAX)
		return false;
	mb->clients[mb->client_count++] = c;
	return true;
}

void
mailbox_detach(mailbox_t* mb, const client_t* c)
{
	for (u32 i = 0; i < mb->client_count; i++)
	{
		if (mb->clients[i] != c)
			continue;
		mb->clients[i] = mb->clients[--mb->client_count];
		return;
	}
}
