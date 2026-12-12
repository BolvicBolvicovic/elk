#define _GNU_SOURCE
#include "tests/tests_utils/mqtt_broker.h"
#include "tests/tests_utils/test_support.h"
#include "util/mqtt_wire.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum
{
	BODY_MAX = 1024,
};

static bool
recv_all(mqtt_broker_t* b, int fd, u8* buf, u32 n)
{
	u32	got = 0;

	while (got < n)
	{
		struct pollfd	p = { .fd = fd, .events = POLLIN };
		ssize_t		rc;

		if (atomic_load(&b->stop) ||
		    atomic_exchange(&b->drop, false))
			return false;
		if (poll(&p, 1, 50) <= 0)
			continue;
		rc = recv(fd, (char*)buf + got, n - got, 0);
		if (rc <= 0)
			return false;
		got += (u32)rc;
	}
	return true;
}

static bool
read_packet(mqtt_broker_t* b, int fd, u8* first, u8* body, u32* len)
{
	u32	n = 0;
	u32	mult = 1;

	if (!recv_all(b, fd, first, 1))
		return false;
	for (u32 i = 0; i < 4; i++)
	{
		u8	byte;

		if (!recv_all(b, fd, &byte, 1))
			return false;
		n += (u32)(byte & 0x7F) * mult;
		mult *= 128;
		if (!(byte & 0x80))
			break;
	}
	if (n > BODY_MAX ||
	    (n && !recv_all(b, fd, body, n)))
		return false;
	*len = n;
	return true;
}

static void
send_publish(int fd, const char* topic, const char* payload)
{
	u8	frame[512];
	u32	n = mqtt_publish_frame(frame, sizeof(frame), topic, (const u8*)payload, (u32)strlen(payload), false);

	ts_send_socket(fd, frame, n);
}

/* Copies a length-prefixed string of the CONNECT into dst; returns the bytes it took. */
static u32
take_string(const u8* body, u32 at, u32 len, char* dst)
{
	u32	n;

	if (at + 2 > len)
		return 0;
	n = (u32)body[at] << 8 | body[at + 1];
	if (n >= MQTT_BROKER_TEXT_MAX ||
	    at + 2 + n > len)
		return 0;
	memcpy(dst, body + at + 2, n);
	dst[n] = '\0';
	return 2 + n;
}

static void
record(mqtt_broker_t* b, u8 flags, const u8* body, u32 len)
{
	u32	topic_len = (u32)body[0] << 8 | body[1];
	u32	slot = atomic_load(&b->records);
	u32	payload_len;

	if (len < 2 ||
	    topic_len >= MQTT_BROKER_TEXT_MAX ||
	    2 + topic_len > len ||
	    slot >= MQTT_BROKER_RECORDS_MAX)
		return;
	payload_len = len - 2 - topic_len;
	if (payload_len >= MQTT_BROKER_TEXT_MAX)
		payload_len = MQTT_BROKER_TEXT_MAX - 1;
	memcpy(b->topics[slot], body + 2, topic_len);
	b->topics[slot][topic_len] = '\0';
	memcpy(b->payloads[slot], body + 2 + topic_len, payload_len);
	b->payloads[slot][payload_len] = '\0';
	b->retained[slot] = (flags & 1) != 0;
	atomic_store(&b->records, slot + 1);
}

static void
session(mqtt_broker_t* b, int fd, bool first_connection)
{
	u8	body[BODY_MAX];
	u8	first;
	u32	len;
	u32	requests = 0;

	atomic_fetch_add(&b->connects, 1);
	atomic_store(&b->conn_fd, fd);
	if (b->mute)
	{
		/* Reads, never answers; ends when the client closes. */
		while (read_packet(b, fd, &first, body, &len))
			;
		return;
	}
	while (read_packet(b, fd, &first, body, &len))
	{
		switch (first & 0xF0)
		{
		case 0x10:
		{
			u8	connack[4] = { 0x20, 0x02, 0x00, b->connack_code };
			u32	id_len = len >= 12 ? (u32)body[10] << 8 | body[11] : 0;
			u32	at = 12 + id_len;

			if (len < 12 ||
			    id_len >= MQTT_BROKER_TEXT_MAX ||
			    at > len)
				return;
			memcpy(b->client_id, body + 12, id_len);
			b->client_id[id_len] = '\0';
			b->user[0] = b->pass[0] = '\0';
			if (body[7] & 0x80)
				at += take_string(body, at, len, b->user);
			if (body[7] & 0x40)
				at += take_string(body, at, len, b->pass);
			atomic_store(&b->connected, true);
			if (b->want_user &&
			    (strcmp(b->user, b->want_user) != 0 ||
			     strcmp(b->pass, b->want_pass ? b->want_pass : "") != 0))
				connack[3] = 4;
			ts_send_socket(fd, connack, sizeof(connack));
			if (connack[3])
				return;
		} break;
		case 0x30:
		{
			record(b, first, body, len);
			if (b->drop_second_request && first_connection && ++requests == 2)
				return;
		} break;
		case 0x80:
		{
			u32	tl = (u32)body[2] << 8 | body[3];
			char	topic[MQTT_BROKER_TEXT_MAX];
			u8	suback[5] = { 0x90, 0x03, body[0], body[1], b->refuse_subscribe ? 0x80 : 0x00 };

			if (tl >= sizeof(topic) ||
			    4 + tl > len)
				return;
			memcpy(topic, body + 4, tl);
			topic[tl] = '\0';
			if (b->drop_second_request && first_connection && ++requests == 2)
				return;
			ts_send_socket(fd, suback, sizeof(suback));
			atomic_fetch_add(&b->subscribes, 1);
			for (u32 i = 0; i < b->retained_count; i++)
				if (mqtt_topic_match(topic, b->retained_topic[i]))
					send_publish(fd, b->retained_topic[i], b->retained_payload[i]);
		} break;
		case 0xA0:
		{
			u8	unsuback[4] = { 0xB0, 0x02, body[0], body[1] };

			atomic_fetch_add(&b->unsubscribes, 1);
			ts_send_socket(fd, unsuback, sizeof(unsuback));
		} break;
		case 0xC0:
		{
			u8	pong[2] = { 0xD0, 0x00 };

			ts_send_socket(fd, pong, sizeof(pong));
		} break;
		case 0xD0: { } break;
		default: { return; }
		}
	}
}

static void*
broker_thread(void* arg)
{
	mqtt_broker_t*	b = arg;
	bool		first = true;

	while (!atomic_load(&b->stop))
	{
		struct pollfd	p = { .fd = b->fd, .events = POLLIN };
		int		fd;

		if (poll(&p, 1, 50) <= 0)
			continue;
		fd = accept(b->fd, NULL, NULL);
		if (fd < 0)
			continue;
		session(b, fd, first);
		first = false;
		atomic_store(&b->conn_fd, -1);
		close(fd);
	}
	return NULL;
}

void
mqtt_broker_push(mqtt_broker_t* b, const char* topic, const char* payload)
{
	send_publish(atomic_load(&b->conn_fd), topic, payload);
}

void
mqtt_broker_retain(mqtt_broker_t* b, const char* topic, const char* payload)
{
	snprintf(b->retained_topic[b->retained_count], MQTT_BROKER_TEXT_MAX, "%s", topic);
	snprintf(b->retained_payload[b->retained_count], MQTT_BROKER_TEXT_MAX, "%s", payload);
	b->retained_count++;
}

bool
mqtt_broker_start(mqtt_broker_t* b)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len = sizeof(addr);

	atomic_store(&b->conn_fd, -1);
	b->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (b->fd < 0 ||
	    bind(b->fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
	    listen(b->fd, 4) != 0 ||
	    getsockname(b->fd, (struct sockaddr*)&addr, &len) != 0)
	{
		if (b->fd >= 0)
			close(b->fd);
		b->fd = -1;
		return false;
	}
	b->port = ntohs(addr.sin_port);
	if (pthread_create(&b->thread, NULL, broker_thread, b) != 0)
	{
		close(b->fd);
		b->fd = -1;
		return false;
	}
	return true;
}

void
mqtt_broker_stop(void* arg)
{
	mqtt_broker_t* b = arg;

	if (b->fd <= 0)
		return;
	atomic_store(&b->stop, true);
	pthread_join(b->thread, NULL);
	close(b->fd);
	b->fd = -1;
}
