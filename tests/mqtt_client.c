/* The MQTT client (elk_client_read()/elk_client_write() on an ELK_TRANSPORT_MQTT client) against a
 * stub broker on its own thread: it answers CONNECT, SUBSCRIBE (with the retained message it was
 * given), UNSUBSCRIBE and PINGREQ, and records every PUBLISH. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include "elk.h"
#include "os/os_time.h"
#include "util/mqtt_wire.h"
#if WITH_TLS
#include "net/net_tls.h"
#endif
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

enum
{
	RETAINED_MAX = 16,
	RECORDS_MAX  = 16,
	TEXT_MAX     = 160,
};

typedef struct broker_t broker_t;

struct broker_t
{
	int		fd;
	u16		port;
	pthread_t	thread;
	atomic_bool	stop;
	atomic_uint	connects;
	atomic_uint	records;
	atomic_int	conn_fd;	/* the connection being served, -1 when none */
	atomic_bool	drop;		/* close the connection at once */
	atomic_uint	unsubscribes;
	atomic_uint	subscribes;
	u8		connack_code;	/* return code of the CONNACK */
	bool		refuse_subscribe;
	bool		drop_second_request;	/* closes the first connection when its second request arrives */
	char		retained_topic[RETAINED_MAX][TEXT_MAX];
	char		retained_payload[RETAINED_MAX][TEXT_MAX];
	u32		retained_count;
	char		topics[RECORDS_MAX][TEXT_MAX];
	char		payloads[RECORDS_MAX][TEXT_MAX];
	bool		retained[RECORDS_MAX];
	char		client_id[TEXT_MAX];
	char		user[TEXT_MAX];		/* what the CONNECT carried */
	char		pass[TEXT_MAX];
	const char*	want_user;		/* refuses (code 4) a CONNECT with other credentials */
	const char*	want_pass;
};

static bool
recv_all(broker_t* b, int fd, u8* buf, u32 n)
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
read_packet(broker_t* b, int fd, u8* first, u8* body, u32* len)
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
	if (n > 1024 ||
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

static void
session(broker_t* b, int fd, bool first_connection)
{
	u8	body[1024];
	u8	first;
	u32	len;
	u32	requests = 0;

	atomic_fetch_add(&b->connects, 1);
	atomic_store(&b->conn_fd, fd);
	while (read_packet(b, fd, &first, body, &len))
	{
		switch (first & 0xF0)
		{
		case 0x10:
		{
			u8	connack[4] = { 0x20, 0x02, 0x00, b->connack_code };
			u32	id_len = (u32)body[10] << 8 | body[11];

			u32	at = 12 + id_len;
			u32	n;

			memcpy(b->client_id, body + 12, id_len);
			b->client_id[id_len] = '\0';
			b->user[0] = b->pass[0] = '\0';
			if (body[7] & 0x80)
			{
				n = (u32)body[at] << 8 | body[at + 1];
				memcpy(b->user, body + at + 2, n);
				b->user[n] = '\0';
				at += 2 + n;
			}
			if (body[7] & 0x40)
			{
				n = (u32)body[at] << 8 | body[at + 1];
				memcpy(b->pass, body + at + 2, n);
				b->pass[n] = '\0';
			}
			if (b->want_user &&
			    (strcmp(b->user, b->want_user) != 0 ||
			     strcmp(b->pass, b->want_pass ? b->want_pass : "") != 0))
				connack[3] = 4;
			ts_send_socket(fd, connack, sizeof(connack));
			if (b->connack_code ||
			    connack[3])
				return;
		} break;
		case 0x30:
		{
			u32	tl = (u32)body[0] << 8 | body[1];
			u32	slot = atomic_load(&b->records);

			if (slot < RECORDS_MAX)
			{
				memcpy(b->topics[slot], body + 2, tl);
				b->topics[slot][tl] = '\0';
				memcpy(b->payloads[slot], body + 2 + tl, len - 2 - tl);
				b->payloads[slot][len - 2 - tl] = '\0';
				b->retained[slot] = (first & 1) != 0;
				atomic_store(&b->records, slot + 1);
			}
			if (b->drop_second_request && first_connection && ++requests == 2)
				return;
		} break;
		case 0x80:
		{
			u32	tl = (u32)body[2] << 8 | body[3];
			char	topic[TEXT_MAX];
			u8	suback[5] = { 0x90, 0x03, body[0], body[1], b->refuse_subscribe ? 0x80 : 0x00 };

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
		default: { return; }
		}
	}
}

static void*
broker_thread(void* arg)
{
	broker_t*	b = arg;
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
		close(fd);
	}
	return NULL;
}

/* Publishes to the connected client, as a broker does when another client publishes. */
static void
push(broker_t* b, const char* topic, const char* payload)
{
	send_publish(atomic_load(&b->conn_fd), topic, payload);
}

static void
retain(broker_t* b, const char* topic, const char* payload)
{
	snprintf(b->retained_topic[b->retained_count], TEXT_MAX, "%s", topic);
	snprintf(b->retained_payload[b->retained_count], TEXT_MAX, "%s", payload);
	b->retained_count++;
}

static bool
broker_start(broker_t* b)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len = sizeof(addr);

	atomic_store(&b->conn_fd, -1);
	b->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (b->fd < 0 ||
	    bind(b->fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
	    listen(b->fd, 4) != 0 ||
	    getsockname(b->fd, (struct sockaddr*)&addr, &len) != 0)
		return false;
	b->port = ntohs(addr.sin_port);
	return pthread_create(&b->thread, NULL, broker_thread, b) == 0;
}

static void
broker_stop(void* arg)
{
	broker_t* b = arg;

	if (b->fd <= 0)
		return;
	atomic_store(&b->stop, true);
	pthread_join(b->thread, NULL);
	close(b->fd);
	b->fd = -1;
}

#if WITH_TLS
/* A TLS front for the stub broker: accepts TLS on its own port, connects to the broker in plain and
 * copies the bytes both ways, so the client's TLS path is tested without a TLS broker. */
typedef struct tls_proxy_t tls_proxy_t;

struct tls_proxy_t
{
	int		fd;
	u16		port;
	u16		target;		/* the stub broker's port */
	pthread_t	thread;
	atomic_bool	stop;
	net_tls_ctx_t	tls;
};

static void
nonblocking(int fd)
{
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
}

static bool
proxy_handshake(net_tls_conn_t* conn, int fd, tls_proxy_t* p)
{
	u64	deadline = os_now_ms() + 3000;

	while (!atomic_load(&p->stop) &&
	       os_now_ms() < deadline)
	{
		net_tls_status_t	st = net_tls_conn_handshake(conn);
		struct pollfd		pf = { .fd = fd, .events = POLLIN };

		if (st == NET_TLS_OK)
			return true;
		if (st != NET_TLS_WANT_READ &&
		    st != NET_TLS_WANT_WRITE)
			return false;
		if (st == NET_TLS_WANT_WRITE)
			pf.events = POLLOUT;
		poll(&pf, 1, 20);
	}
	return false;
}

static void
proxy_serve(tls_proxy_t* p, int fd)
{
	struct sockaddr_in	to = { .sin_family = AF_INET, .sin_port = htons(p->target),
				       .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	net_tls_conn_t*		conn;
	int			up = socket(AF_INET, SOCK_STREAM, 0);

	nonblocking(fd);
	conn = net_tls_conn_new(&p->tls, fd, 3000);
	if (!conn)
	{
		close(up);
		return;
	}
	if (proxy_handshake(conn, fd, p) &&
	    connect(up, (struct sockaddr*)&to, sizeof(to)) == 0)
	{
		nonblocking(up);
		while (!atomic_load(&p->stop))
		{
			char		buf[1024];
			int		n = 0;
			struct pollfd	pf[2] = { { .fd = fd, .events = POLLIN }, { .fd = up, .events = POLLIN } };
			net_tls_status_t st;

			poll(pf, 2, 20);
			st = net_tls_conn_read(conn, buf, sizeof(buf), &n);
			if (st == NET_TLS_EOF ||
			    st == NET_TLS_ERROR)
				break;
			if (st == NET_TLS_OK &&
			    n > 0)
				(void)ts_send_socket(up, (const u8*)buf, (u32)n);
			if (pf[1].revents & POLLIN)
			{
				ssize_t	got = recv(up, buf, sizeof(buf), 0);
				int	sent = 0;

				if (got <= 0)
					break;
				while (sent < got &&
				       !atomic_load(&p->stop))
				{
					int	w = 0;

					st = net_tls_conn_write(conn, buf + sent, (int)got - sent, &w);
					if (st == NET_TLS_OK)
						sent += w;
					else if (st != NET_TLS_WANT_READ &&
						 st != NET_TLS_WANT_WRITE)
						break;
					else
						poll(&(struct pollfd){ .fd = fd, .events = POLLIN | POLLOUT }, 1, 20);
				}
			}
		}
	}
	net_tls_conn_close(conn);
	close(up);
}

static void*
proxy_thread(void* arg)
{
	tls_proxy_t*	p = arg;

	while (!atomic_load(&p->stop))
	{
		struct pollfd	pf = { .fd = p->fd, .events = POLLIN };
		int		fd;

		if (poll(&pf, 1, 50) <= 0)
			continue;
		fd = accept(p->fd, NULL, NULL);
		if (fd < 0)
			continue;
		proxy_serve(p, fd);
		close(fd);
	}
	return NULL;
}

static bool
proxy_start(tls_proxy_t* p, u16 target)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len = sizeof(addr);

	p->target = target;
	p->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (p->fd < 0 ||
	    bind(p->fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
	    listen(p->fd, 4) != 0 ||
	    getsockname(p->fd, (struct sockaddr*)&addr, &len) != 0 ||
	    !net_tls_ctx_init(&p->tls, &(net_tls_config_t){ .certificate = "tests/tls/server.pem",
							   .private_key = "tests/tls/server.key" }))
		return false;
	p->port = ntohs(addr.sin_port);
	return pthread_create(&p->thread, NULL, proxy_thread, p) == 0;
}

static void
proxy_stop(void* arg)
{
	tls_proxy_t*	p = arg;

	atomic_store(&p->stop, true);
	if (p->thread)
		pthread_join(p->thread, NULL);
	if (p->fd >= 0)
		close(p->fd);
	net_tls_ctx_close(&p->tls);
}
#endif


static elk_client_t*
mqtt_client_retaining(const broker_t* b, const char* id, bool retain)
{
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*		c = NULL;

	o.transport  = ELK_TRANSPORT_MQTT;
	o.port       = b->port;
	o.timeout_ms = 2000;
	o.client_id  = id;
	o.retain     = retain;
	elk_client_open(&o, &c);
	return c;
}

static elk_client_t*
mqtt_client_as(const broker_t* b, const char* user, const char* pass)
{
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*		c = NULL;

	o.transport  = ELK_TRANSPORT_MQTT;
	o.port       = b->port;
	o.timeout_ms = 2000;
	o.username   = user;
	o.password   = pass;
	elk_client_open(&o, &c);
	return c;
}

static elk_client_t*
mqtt_client(const broker_t* b, const char* id)
{
	return mqtt_client_retaining(b, id, false);
}

static elk_target_t
topic_target(const char* topic, elk_value_type_t type)
{
	return (elk_target_t){ .id.mqtt = topic, .type = type };
}

TEST(MqttClientReadsRetainedValuesOfEveryType)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t;
	char		text[32];

	retain(&b, "plant/flag", "true");
	retain(&b, "plant/bit", "0");
	retain(&b, "plant/count", "70000");
	retain(&b, "plant/offset", "-1234");
	retain(&b, "plant/big", "18446744073709551615");
	retain(&b, "plant/min", "-9223372036854775808");
	retain(&b, "plant/temp", "21.5");
	retain(&b, "plant/name", "boiler");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "reader-1");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);

	t = topic_target("plant/flag", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_BOOL);
	ASSERT_EQ(v.value.as_bool);
	t = topic_target("plant/bit", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(!v.value.as_bool);
	t = topic_target("plant/count", ELK_TYPE_U32);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_U32);
	ASSERT_EQ(v.value.as_u32, 70000);
	t = topic_target("plant/offset", ELK_TYPE_S16);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_S16);
	ASSERT_EQ(v.value.as_s16, -1234);
	t = topic_target("plant/big", ELK_TYPE_U64);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u64 == 18446744073709551615ull);
	t = topic_target("plant/min", ELK_TYPE_S64);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_s64 == INT64_MIN);
	t = topic_target("plant/temp", ELK_TYPE_F32);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_F32);
	ASSERT_EQ(v.value.as_f32 == 21.5f);
	t = topic_target("plant/name", ELK_TYPE_STRING);
	v = (elk_value_t){ .text = text, .text_size = sizeof(text) };
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_STRING);
	ASSERT_EQ(text, "boiler");
	v.text_size = 4;
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_INVALID);
	/* One connection served every call, under the client id. */
	ASSERT_EQ(atomic_load(&b.connects), 1);
	ASSERT_EQ(b.client_id, "reader-1");
}

TEST(MqttClientAnswersAtOnceWhenNothingIsRetained)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/none", ELK_TYPE_U16);
	u64		start;

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, NULL);
	DEFER(ts_defer_client_close, &c);
	start = os_now_ms();
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_NO_VALUE);
	ASSERT_EQ(os_now_ms() - start < 1000);		/* not the 2000 ms timeout */
	ASSERT_EQ(strstr(elk_client_last_error(c), "plant/none") != NULL);
	ASSERT_EQ(b.client_id, "elk-client");
}

TEST(MqttClientWritesValuesAsText)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t;

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "writer");
	DEFER(ts_defer_client_close, &c);

	t = topic_target("plant/set/flag", ELK_TYPE_BOOL);
	v = (elk_value_t)ELK_BOOL(true);
	ASSERT_EQ(elk_client_write(c, 1, &t, &v), ELK_OK);
	t = topic_target("plant/set/offset", ELK_TYPE_S32);
	v = (elk_value_t)ELK_S32(-70000);
	ASSERT_EQ(elk_client_write(c, 1, &t, &v), ELK_OK);
	t = topic_target("plant/set/big", ELK_TYPE_U64);
	v = (elk_value_t)ELK_U64(18446744073709551615ull);
	ASSERT_EQ(elk_client_write(c, 1, &t, &v), ELK_OK);
	t = topic_target("plant/set/temp", ELK_TYPE_F32);
	v = (elk_value_t)ELK_F32(0.1f);
	ASSERT_EQ(elk_client_write(c, 1, &t, &v), ELK_OK);
	v = (elk_value_t)ELK_F32(7.0f);
	ASSERT_EQ(elk_client_write(c, 1, &t, &v), ELK_OK);
	t = topic_target("plant/set/name", ELK_TYPE_STRING);
	v = (elk_value_t)ELK_TEXT("pump 2");
	ASSERT_EQ(elk_client_write(c, 1, &t, &v), ELK_OK);

	ASSERT_EQ(atomic_load(&b.records), 6);
	ASSERT_EQ(b.topics[0], "plant/set/flag");
	ASSERT_EQ(b.payloads[0], "true");
	ASSERT_EQ(b.payloads[1], "-70000");
	ASSERT_EQ(b.payloads[2], "18446744073709551615");
	ASSERT_EQ(b.payloads[3], "0.1");
	ASSERT_EQ(b.payloads[4], "7");
	ASSERT_EQ(b.topics[5], "plant/set/name");
	ASSERT_EQ(b.payloads[5], "pump 2");
}

TEST(MqttClientPublishesRetainedOnlyWhenAsked)
{
	broker_t	b = { 0 };
	elk_target_t	t = topic_target("plant/set/flag", ELK_TYPE_BOOL);
	elk_value_t	v = (elk_value_t)ELK_BOOL(true);
	elk_client_t*	plain;
	elk_client_t*	retaining;

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	plain = mqtt_client(&b, "plain");
	ASSERT_EQ(elk_client_write(plain, 1, &t, &v), ELK_OK);
	elk_client_close(plain);	/* the stub broker serves one connection at a time */
	retaining = mqtt_client_retaining(&b, "retaining", true);
	DEFER(ts_defer_client_close, &retaining);
	ASSERT_EQ(elk_client_write(retaining, 1, &t, &v), ELK_OK);

	ASSERT_EQ(atomic_load(&b.records), 2);
	ASSERT_EQ(b.retained[0], false);
	ASSERT_EQ(b.retained[1], true);
}

TEST(MqttClientRefusesWhatDoesNotFit)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t;
	uint16_t	regs[1];

	retain(&b, "plant/word", "hello");
	retain(&b, "plant/big", "70000");
	retain(&b, "plant/frac", "2.5");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "strict");
	DEFER(ts_defer_client_close, &c);

	/* A payload that is not the type: a malformed answer, nothing stored. */
	t = topic_target("plant/word", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/word", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/big", ELK_TYPE_U16);		/* 70000 does not fit */
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/frac", ELK_TYPE_S16);		/* a fraction into an integer */
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_FRAME);
	/* Arguments: no topic, a wildcard, no type. */
	t = (elk_target_t){ .type = ELK_TYPE_U16 };
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_INVALID);
	t = topic_target("plant/+", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_INVALID);
	t = topic_target("plant/#", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(c, 1, &t, &ELK_U16(1)), ELK_ERR_INVALID);
	/* A value that does not fit the type is refused before anything is sent. */
	t = topic_target("plant/set/x", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(c, 1, &t, &ELK_U32(65536)), ELK_ERR_INVALID);	/* another type than the target */
	ASSERT_EQ(elk_client_write(c, 1, &t, &ELK_F32(1.5f)), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_write(c, 1, &t, &ELK_BOOL(true)), ELK_ERR_INVALID);
	ASSERT_EQ(atomic_load(&b.records), 0);
	/* The Modbus calls are not for this client. */
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_client_last_error(c), "MQTT") != NULL);
	/* And a topic alone is no target for a Modbus client. */
	{
		elk_client_t* modbus = NULL;
		elk_client_options_t o = elk_client_options_defaults();

		ASSERT_EQ(elk_client_open(&o, &modbus), ELK_OK);
		DEFER(ts_defer_client_close, &modbus);
		t = topic_target("plant/a", ELK_TYPE_U16);
		t.id.modbus.space = ELK_SPACE_NONE;			/* only a topic: no Modbus table */
		ASSERT_EQ(elk_client_read(modbus, 1, &t, &v), ELK_ERR_INVALID);
	}
}

TEST(MqttClientReportsBrokerFailures)
{
	broker_t	b = { .connack_code = 5 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/a", ELK_TYPE_U16);

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "refused");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "return code 5") != NULL);
	ASSERT_EQ(elk_client_write(c, 1, &t, &ELK_U16(1)), ELK_ERR_IO);
}

TEST(MqttClientSendsItsCredentialsAndReportsARefusal)
{
	broker_t		b = { .want_user = "operator", .want_pass = "s3cret" };
	elk_client_t*		c;
	elk_client_options_t	o = elk_client_options_defaults();
	elk_value_t		v;
	elk_target_t		t = topic_target("plant/a", ELK_TYPE_U16);

	retain(&b, "plant/a", "5");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));

	c = mqtt_client_as(&b, "operator", "s3cret");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(b.user, "operator");
	ASSERT_EQ(b.pass, "s3cret");
	elk_client_close(c);

	c = mqtt_client_as(&b, "operator", "wrong");
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "return code 4: bad user name or password") != NULL);
	elk_client_close(c);

	/* A password without a user name, or a credential past 127 bytes, is no client at all. */
	o.transport = ELK_TRANSPORT_MQTT;
	o.password  = "x";
	c = NULL;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
	ASSERT(c == NULL);
}

TEST(MqttClientSubscribeRefused)
{
	broker_t	b = { .refuse_subscribe = true };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/a", ELK_TYPE_U16);

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "nosub");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "refused to subscribe") != NULL);
}

TEST(MqttClientConnectsAgainAfterTheBrokerDropsIt)
{
	broker_t	b = { .drop_second_request = true };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/n", ELK_TYPE_U16);

	retain(&b, "plant/n", "5");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "again");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(atomic_load(&b.connects), 1);
	/* The broker closes the connection when the second request arrives: the call is repeated once
	 * on a new connection. */
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 5);
	ASSERT_EQ(atomic_load(&b.connects), 2);
}

#if WITH_TLS
TEST(MqttClientTalksTlsAndChecksTheServer)
{
	broker_t		b = { 0 };
	tls_proxy_t		proxy = { .fd = -1 };
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*		c = NULL;
	elk_value_t		v;
	elk_target_t		t = topic_target("plant/a", ELK_TYPE_U16);

	retain(&b, "plant/a", "5");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	DEFER(proxy_stop, &proxy);
	ASSERT_EQ(proxy_start(&proxy, b.port));

	o.transport   = ELK_TRANSPORT_MQTT;
	o.port        = proxy.port;
	o.timeout_ms  = 2000;
	o.tls_enabled = true;
	o.tls_ca_file = "tests/tls/ca.pem";
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 5);
	elk_client_close(c);
	c = NULL;

	/* A client that does not trust the certificate gets no value. */
	o.tls_ca_file = NULL;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "TLS") != NULL);
}
#endif

TEST(MqttClientNeedsABroker)
{
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*		c = NULL;
	elk_value_t		v;
	elk_target_t		t = topic_target("plant/a", ELK_TYPE_U16);

	o.transport  = ELK_TRANSPORT_MQTT;
	o.port       = ts_free_port();		/* nothing listens */
	o.timeout_ms = 300;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, 1, &t, &v), ELK_ERR_IO);
	o.client_id = "";
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
}

/* A client of the fixture's broker with a mailbox that its subscriptions feed. */
static elk_target_t
filter_target(const char* filter, elk_value_type_t type)
{
	return (elk_target_t){ .id.mqtt = filter, .type = type };
}

TEST(MqttSubscribeFeedsOneMailboxFromManyTopicsInOrder)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	temps = filter_target("plant/+/temp", ELK_TYPE_F32);
	elk_target_t	flag = filter_target("plant/flag", ELK_TYPE_BOOL);
	elk_target_t	name = filter_target("plant/name", ELK_TYPE_STRING);

	retain(&b, "plant/a/temp", "21.5");
	retain(&b, "plant/flag", "true");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "sub-1");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);

	ASSERT_EQ(elk_client_subscribe(c, &temps, mb), ELK_OK);
	ASSERT_EQ(elk_client_subscribe(c, &flag, mb), ELK_OK);
	ASSERT_EQ(elk_client_subscribe(c, &name, mb), ELK_OK);

	/* The retained messages are there at once, in the order the broker sent them. */
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/a/temp");
	ASSERT_EQ(m.value.type, ELK_TYPE_F32);
	ASSERT_EQ(m.value.value.as_f32 == 21.5f);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/flag");
	ASSERT_EQ(m.value.type, ELK_TYPE_BOOL);
	ASSERT_EQ(m.value.value.as_bool);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_ERR_TIMEOUT);

	/* Later messages of every topic come in the order they were published. */
	push(&b, "plant/b/temp", "19");
	push(&b, "plant/name", "boiler");
	push(&b, "plant/a/temp", "22.25");
	push(&b, "plant/other", "ignored");		/* no subscription matches */
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/b/temp");
	ASSERT_EQ(m.value.value.as_f32 == 19.0f);
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/name");
	ASSERT_EQ(m.value.type, ELK_TYPE_STRING);
	ASSERT_EQ(m.value.text, m.text);
	ASSERT_EQ(m.text, "boiler");
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/a/temp");
	ASSERT_EQ(m.value.value.as_f32 == 22.25f);
	ASSERT_EQ(m.time_ms > 0);
	ASSERT_EQ(elk_mailbox_receive(mb, 100, &m), ELK_ERR_TIMEOUT);
	ASSERT_EQ(elk_mailbox_dropped(mb), 0);
	ASSERT_EQ(atomic_load(&b.connects), 1);
}

TEST(MqttMailboxDropsTheOldestWhenFullAndCountsWhatIsNotAValue)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);
	char		payload[16];

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "sub-2");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);
	ASSERT_EQ(elk_client_subscribe(c, &n, mb), ELK_OK);

	/* 70 messages reach the client before the host looks at the mailbox: the 6 oldest are dropped. */
	for (int i = 1; i <= 70; i++)
	{
		snprintf(payload, sizeof(payload), "%d", i);
		push(&b, "plant/n", payload);
	}
	ASSERT_EQ(elk_client_write(c, 1, &(elk_target_t){ .id.mqtt = "plant/x", .type = ELK_TYPE_U16 }, &ELK_U16(1)), ELK_OK);
	ASSERT_EQ(elk_mailbox_dropped(mb), 6);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 7);
	for (int i = 8; i <= 70; i++)
	{
		ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_OK);
		ASSERT_EQ(m.value.value.as_u16, i);
	}
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_ERR_TIMEOUT);

	/* A payload that is not a value of the type is counted and skipped. */
	push(&b, "plant/n", "abc");
	push(&b, "plant/n", "70000");
	push(&b, "plant/n", "8");
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 8);
	ASSERT_EQ(elk_mailbox_dropped(mb), 8);
}

TEST(MqttUnsubscribeStopsTheMessagesAndTellsTheBroker)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "sub-3");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);
	ASSERT_EQ(elk_client_subscribe(c, &n, mb), ELK_OK);
	push(&b, "plant/n", "1");
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(elk_client_unsubscribe(c, &n, mb), ELK_OK);
	ASSERT_EQ(atomic_load(&b.unsubscribes), 1);
	push(&b, "plant/n", "2");
	ASSERT_EQ(elk_client_write(c, 1, &(elk_target_t){ .id.mqtt = "plant/x", .type = ELK_TYPE_U16 }, &ELK_U16(1)), ELK_OK);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_ERR_INVALID);	/* nothing feeds it any more */
	ASSERT_EQ(elk_client_unsubscribe(c, &n, mb), ELK_ERR_INVALID);	/* not subscribed */
}

TEST(MqttSubscriptionsComeBackWhenTheConnectionIsLost)
{
	broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);

	retain(&b, "plant/n", "5");
	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "sub-4");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);
	ASSERT_EQ(elk_client_subscribe(c, &n, mb), ELK_OK);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 5);

	atomic_store(&b.drop, true);			/* the broker closes the connection */
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_ERR_IO);
	/* The next wait connects again and subscribes again: the retained message comes once more. */
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 5);
	ASSERT_EQ(atomic_load(&b.connects), 2);
	ASSERT_EQ(atomic_load(&b.subscribes), 2);
}

TEST(MqttSubscribeRefusesWhatCannotBeServed)
{
	broker_t	b = { .refuse_subscribe = true };
	elk_client_t*	c;
	elk_client_t*	modbus = NULL;
	elk_client_options_t o = elk_client_options_defaults();
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	t = filter_target("plant/n", ELK_TYPE_U16);
	char		filter[16];

	DEFER(broker_stop, &b);
	ASSERT_EQ(broker_start(&b));
	c = mqtt_client(&b, "sub-5");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);
	ASSERT_EQ(elk_client_subscribe(c, &t, mb), ELK_ERR_IO);	/* the broker refused */
	ASSERT_EQ(strstr(elk_client_last_error(c), "refused to subscribe") != NULL);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_ERR_INVALID);	/* nothing feeds it */

	/* Modbus has no subscriptions; bad arguments. */
	ASSERT_EQ(elk_client_open(&o, &modbus), ELK_OK);
	DEFER(ts_defer_client_close, &modbus);
	ASSERT_EQ(elk_client_subscribe(modbus, &t, mb), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_subscribe(c, &(elk_target_t){ .type = ELK_TYPE_U16 }, mb), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_subscribe(c, &t, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_mailbox_receive(NULL, 0, &m), ELK_ERR_INVALID);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, NULL), ELK_ERR_INVALID);

	/* A client holds 8 subscriptions. */
	b.refuse_subscribe = false;
	for (int i = 0; i < 8; i++)
	{
		snprintf(filter, sizeof(filter), "plant/%d", i);
		ASSERT_EQ(elk_client_subscribe(c, &(elk_target_t){ .id.mqtt = filter, .type = ELK_TYPE_U16 }, mb), ELK_OK);
	}
	ASSERT_EQ(elk_client_subscribe(c, &(elk_target_t){ .id.mqtt = "plant/9", .type = ELK_TYPE_U16 }, mb), ELK_ERR_INVALID);
}

TEST(MqttMailboxAndClientMayEndInEitherOrder)
{
	broker_t	b = { 0 };
	broker_t	b2 = { 0 };
	elk_client_t*	first;
	elk_client_t*	second;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);

	retain(&b, "plant/n", "3");
	retain(&b2, "plant/n", "4");
	DEFER(broker_stop, &b);
	DEFER(broker_stop, &b2);
	ASSERT_EQ(broker_start(&b));
	ASSERT_EQ(broker_start(&b2));
	first  = mqtt_client(&b, "sub-6");
	second = mqtt_client(&b2, "sub-7");
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	ASSERT_EQ(elk_client_subscribe(first, &n, mb), ELK_OK);
	ASSERT_EQ(elk_client_subscribe(second, &n, mb), ELK_OK);
	/* Two clients feed one mailbox. */
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	elk_client_close(first);			/* the client first: the mailbox forgets it */
	ASSERT_EQ(elk_mailbox_receive(mb, 100, &m), ELK_ERR_TIMEOUT);
	elk_mailbox_destroy(mb);			/* the mailbox first: the client forgets it */
	ASSERT_EQ(elk_client_write(second, 1, &(elk_target_t){ .id.mqtt = "plant/x", .type = ELK_TYPE_U16 }, &ELK_U16(1)), ELK_OK);
	elk_client_close(second);
}

TEST(MqttTopicFiltersMatchLikeMqtt)
{
	ASSERT_EQ(mqtt_topic_match("a/b", "a/b"));
	ASSERT_EQ(!mqtt_topic_match("a/b", "a/c"));
	ASSERT_EQ(mqtt_topic_match("a/+", "a/b"));
	ASSERT_EQ(mqtt_topic_match("a/+/c", "a/b/c"));
	ASSERT_EQ(!mqtt_topic_match("a/+", "a/b/c"));
	ASSERT_EQ(mqtt_topic_match("a/#", "a/b/c"));
	ASSERT_EQ(mqtt_topic_match("a/#", "a"));
	ASSERT_EQ(mqtt_topic_match("#", "a/b"));
	ASSERT_EQ(!mqtt_topic_match("#", "$SYS/x"));
	ASSERT_EQ(mqtt_topic_match("$SYS/#", "$SYS/x"));
	ASSERT_EQ(!mqtt_topic_match("a/b", "a/b/c"));
	ASSERT_EQ(!mqtt_topic_match("a/b/c", "a/b"));
	ASSERT_EQ(mqtt_topic_match("+", "a"));
	ASSERT_EQ(!mqtt_topic_match("+", "a/b"));
}
