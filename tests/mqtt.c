/* MQTT publisher: elk connects to a broker (a stub TCP server on its own thread), publishes the
 * MQTT-mapped points when they change, and maps the device faults onto the publish. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include "elk.h"
#include "os/os_time.h"
#include "vlib/macros.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

enum
{
	BROKER_RECORDS_MAX = 128,
	BROKER_TOPIC_MAX   = 160,
	BROKER_PAYLOAD_MAX = 64,
	BROKER_CLIENT_MAX  = 64,
	BROKER_BODY_MAX    = 1024,
	BROKER_IDLE_MS	   = 200,
	WAIT_MS		   = 3000,
};

typedef struct broker_t broker_t;

/* The stub broker: accepts one connection, answers CONNECT with CONNACK and records every
 * PUBLISH. It runs on its own thread; the context is stepped on the main one. */
struct broker_t
{
	int		fd;
	u16		port;
	pthread_t	thread;
	atomic_bool	stop;
	atomic_bool	connected;	/**< a CONNECT arrived */
	atomic_uint	records;	/**< publishes recorded so far */
	atomic_uint	connects;	/**< connections accepted so far */
	bool		mute;		/**< never answer CONNECT (set before broker_start) */
	char		client_id[BROKER_CLIENT_MAX];
	char		user[BROKER_CLIENT_MAX];	/**< user name and password of the CONNECT */
	char		pass[BROKER_CLIENT_MAX];
	char		topics[BROKER_RECORDS_MAX][BROKER_TOPIC_MAX];
	char		payloads[BROKER_RECORDS_MAX][BROKER_PAYLOAD_MAX];
	bool		retained[BROKER_RECORDS_MAX];	/**< the retain flag of each publish */
};

/* 1 when all n bytes arrived, -1 when the peer closed (or the broker is stopping), 0 when the
 * idle timeout passed first. */
static int
broker_recv(broker_t* b, int fd, u8* buf, u32 n)
{
	u32	got = 0;
	u64	deadline = os_now_ms() + BROKER_IDLE_MS;

	while (got < n)
	{
		ssize_t	rc;

		if (atomic_load(&b->stop))
			return -1;
		rc = recv(fd, (char*)buf + got, n - got, 0);
		if (rc > 0)
		{
			got += (u32)rc;
			deadline = os_now_ms() + BROKER_IDLE_MS;
			continue;
		}
		if (rc == 0)
			return -1;
		if (os_now_ms() >= deadline)
			return 0;
	}
	return 1;
}

/* Reads one MQTT packet: 1 on success, -1 when the connection is over. */
static int
broker_packet(broker_t* b, int fd, u8* type, u8* body, u32* len)
{
	u8	first = 0;
	u32	n = 0;
	u32	mult = 1;

	if (broker_recv(b, fd, &first, 1) != 1)
		return -1;
	for (u32 i = 0; i < 4; i++)
	{
		u8	byte = 0;

		if (broker_recv(b, fd, &byte, 1) != 1)
			return -1;
		n += (u32)(byte & 0x7F) * mult;
		mult *= 128;
		if (!(byte & 0x80))
			break;
	}
	if (n > BROKER_BODY_MAX)
		return -1;
	if (n > 0 &&
	    broker_recv(b, fd, body, n) != 1)
		return -1;
	*type = first;
	*len = n;
	return 1;
}

static void
broker_record(broker_t* b, u8 flags, const u8* body, u32 len)
{
	u32	topic_len = (u32)body[0] << 8 | body[1];
	u32	slot;
	u32	payload_len;

	if (len < 2 ||
	    topic_len >= BROKER_TOPIC_MAX ||
	    2 + topic_len > len)
		return;
	slot = atomic_load(&b->records);
	if (slot >= BROKER_RECORDS_MAX)
		return;
	payload_len = len - 2 - topic_len;
	if (payload_len >= BROKER_PAYLOAD_MAX)
		payload_len = BROKER_PAYLOAD_MAX - 1;
	memcpy(b->topics[slot], body + 2, topic_len);
	b->topics[slot][topic_len] = '\0';
	memcpy(b->payloads[slot], body + 2 + topic_len, payload_len);
	b->payloads[slot][payload_len] = '\0';
	b->retained[slot] = (flags & 1) != 0;
	atomic_store(&b->records, slot + 1);
}

static void
broker_session(broker_t* b, int fd)
{
	static const u8	CONNACK[] = { 0x20, 0x02, 0x00, 0x00 };
	static const u8	PINGRESP[] = { 0xD0, 0x00 };
	u8		body[BROKER_BODY_MAX];
	u8		type = 0;
	u32		len = 0;
	int		rc;

	atomic_fetch_add(&b->connects, 1);
	if (b->mute)
	{
		/* Accepts and reads, never answers; ends when the client closes. */
		while (!atomic_load(&b->stop))
		{
			struct pollfd	p = { .fd = fd, .events = POLLIN };

			if (poll(&p, 1, 50) > 0 &&
			    recv(fd, body, sizeof(body), 0) <= 0)
				return;
		}
		return;
	}
	rc = broker_packet(b, fd, &type, body, &len);
	if (rc != 1 ||
	    type != 0x10)
		return;
	/* CONNECT: 2-byte name length, "MQTT", level, flags, keep-alive, then the client id. */
	if (len >= 12)
	{
		u32	id_len = (u32)body[10] << 8 | body[11];

		if (id_len < BROKER_CLIENT_MAX &&
		    12 + id_len <= len)
		{
			memcpy(b->client_id, body + 12, id_len);
			b->client_id[id_len] = '\0';
			for (u32 at = 12 + id_len, flag = 0x80; flag != 0x20 && at + 2 <= len; flag >>= 1)
			{
				u32	n = (u32)body[at] << 8 | body[at + 1];
				char*	dst = flag == 0x80 ? b->user : b->pass;

				if ((body[7] & flag) == 0)
					continue;
				if (n >= BROKER_CLIENT_MAX ||
				    at + 2 + n > len)
					break;
				memcpy(dst, body + at + 2, n);
				dst[n] = '\0';
				at += 2 + n;
			}
			atomic_store(&b->connected, true);
		}
	}
	(void)ts_send_socket(fd, CONNACK, sizeof(CONNACK));
	for (;;)
	{
		rc = broker_packet(b, fd, &type, body, &len);
		if (rc != 1)
			return;
		switch (type & 0xF0)
		{
		case 0x30: { broker_record(b, type, body, len); } break;
		case 0xC0: { (void)ts_send_socket(fd, PINGRESP, sizeof(PINGRESP)); } break;
		case 0xD0: { } break;
		case 0xE0: { return; }
		default: { return; }
		}
	}
}

static void*
broker_thread(void* arg)
{
	broker_t* b = arg;

	while (!atomic_load(&b->stop))
	{
		struct pollfd	p = { .fd = b->fd, .events = POLLIN };
		int		fd;

		if (poll(&p, 1, 50) <= 0)
			continue;
		fd = accept(b->fd, NULL, NULL);
		if (fd < 0)
			continue;
		broker_session(b, fd);
		close(fd);
	}
	return NULL;
}

static bool
broker_start_mode(broker_t* b, bool mute)
{
	struct sockaddr_in	addr = { .sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK) };
	socklen_t		len = sizeof(addr);
	int			on = 1;

	memset(b, 0, sizeof(*b));
	b->mute = mute;
	b->fd = socket(AF_INET, SOCK_STREAM, 0);
	if (b->fd < 0)
		return false;
	if (setsockopt(b->fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on)) != 0 ||
	    bind(b->fd, (struct sockaddr*)&addr, sizeof(addr)) != 0 ||
	    listen(b->fd, 4) != 0 ||
	    getsockname(b->fd, (struct sockaddr*)&addr, &len) != 0)
	{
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

static bool
broker_start(broker_t* b)
{
	return broker_start_mode(b, false);
}

/* DEFER callback: stops the thread and closes the listener. Safe to call twice. */
static void
broker_stop(void* arg)
{
	broker_t* b = arg;

	if (b->fd < 0)
		return;
	atomic_store(&b->stop, true);
	shutdown(b->fd, SHUT_RDWR);
	pthread_join(b->thread, NULL);
	close(b->fd);
	b->fd = -1;
}

/* Loads `text` into a new context; NULL with `error` filled when it does not load. */
static elk_t*
load(const char* text, char* error, size_t cap)
{
	elk_t* ctx = NULL;

	if (elk_create(&ctx) != ELK_OK)
		return NULL;
	if (elk_load_config_text(ctx, text) != ELK_OK)
	{
		snprintf(error, cap, "%s", elk_last_error(ctx));
		elk_destroy(ctx);
		return NULL;
	}
	return ctx;
}

/* Steps the context until `b` has recorded a publish of `topic` with `payload`. */
static bool
wait_publish(elk_t* ctx, broker_t* b, const char* topic, const char* payload, u32 timeout_ms)
{
	u64	deadline = os_now_ms() + timeout_ms;

	for (;;)
	{
		u32	n = atomic_load(&b->records);

		for (u32 i = 0; i < n; i++)
			if (strcmp(b->topics[i], topic) == 0 &&
			    strcmp(b->payloads[i], payload) == 0)
				return true;
		if (os_now_ms() >= deadline)
			return false;
		(void)elk_step(ctx, 5);
	}
}

/* A broker, a context and an endpoint that serves the device, so elk_step() drives the remote. */
static elk_t*
start_context_with(broker_t* b, const char* remote_options, const char* device)
{
	char		text[8192];
	char		error[256] = "";
	elk_t*		ctx;
	elk_endpoint_t*	ep = NULL;

	snprintf(text, sizeof(text),
		 "(endpoint \"ep\" (transport tcp) (address \"127.0.0.1\") (port %u))\n"
		 "(remote \"broker\" (transport mqtt) (address \"127.0.0.1\") (port %u) %s)\n%s\n",
		 ts_free_port(), (unsigned)b->port, remote_options, device);
	ctx = load(text, error, sizeof(error));
	ASSERT_MSG(ctx != NULL, "%s", error);
	if (!ctx)
		return NULL;
	ASSERT_EQ(elk_endpoint_create_from_config(ctx, &ep), ELK_OK);
	return ctx;
}

static elk_t*
start_context(broker_t* b, const char* device)
{
	return start_context_with(b, "", device);
}

static const char*
counter_topic(broker_t* b, char* out, size_t cap)
{
	snprintf(out, cap, "127.0.0.1:%u/boiler/counter", (unsigned)b->port);
	return out;
}

TEST(MqttPublishesOnConnectAndOnChange)
{
	broker_t	broker;
	elk_t*		ctx;
	char		topic[160];
	char		temp[160];

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
			    "         readable)\n"
			    "  (point \"counter\" (id (modbus (holding 2)) (mqtt \"/counter\")) (type u16) (ramp (from 0) (to 2) (step 1) (every-ms 100))\n"
			    "         readable))");
	DEFER(ts_defer_destroy, &ctx);

	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)broker.port);
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS), "no temperature publish");
	ASSERT(wait_publish(ctx, &broker, counter_topic(&broker, temp, sizeof(temp)), "1", WAIT_MS));
	ASSERT(atomic_load(&broker.connected));
	ASSERT_MSG(strcmp(broker.client_id, "broker") == 0, "client id: %s", broker.client_id);
}

TEST(MqttRetainFlagIsClearUnlessTheRemoteAsksForIt)
{
	static const char*	DEVICE =
		"(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
		"  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
		"         readable))";
	static const char*	OPTIONS[] = { "", "(retain #t)" };
	char			topic[160];

	for (u32 i = 0; i < 2; i++)
	{
		broker_t	broker;
		elk_t*		ctx;

		ASSERT(broker_start(&broker));
		DEFER(broker_stop, &broker);
		ctx = start_context_with(&broker, OPTIONS[i], DEVICE);
		DEFER(ts_defer_destroy, &ctx);
		snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)broker.port);
		ASSERT_MSG(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS), "no publish, retain option %u", i);
		ASSERT_EQ(broker.retained[0], i == 1);
	}
}

TEST(MqttPublisherSendsTheCredentialsOfItsRemote)
{
	broker_t	broker;
	elk_t*		ctx;
	char		topic[160];

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	ctx = start_context_with(&broker, "(username \"operator\") (password \"s3cret\")",
				 "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
				 "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
				 "         readable))");
	DEFER(ts_defer_destroy, &ctx);
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)broker.port);
	ASSERT(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS));
	ASSERT_EQ(broker.user, "operator");
	ASSERT_EQ(broker.pass, "s3cret");
}

TEST(MqttReconnectsWhenTheBrokerNeverAnswersConnect)
{
	broker_t	broker;
	elk_t*		ctx;
	u64		deadline;

	ASSERT(broker_start_mode(&broker, true));
	DEFER(broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
			    "         readable))");
	DEFER(ts_defer_destroy, &ctx);
	/* The broker accepts the TCP connection and stays silent: the CONNACK deadline (10 s) drops it
	 * and the publisher connects again. */
	deadline = os_now_ms() + 15000;
	while (atomic_load(&broker.connects) < 2 &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 50);
	ASSERT_MSG(atomic_load(&broker.connects) >= 2, "connects: %u", atomic_load(&broker.connects));
	ASSERT_EQ(atomic_load(&broker.records), 0u);
}

TEST(MqttPublishesWithoutAnEndpoint)
{
	broker_t	broker;
	elk_t*		ctx;
	char		text[600];
	char		error[256] = "";
	char		topic[160];

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	snprintf(text, sizeof(text),
		 "(remote \"broker\" (transport mqtt) (address \"127.0.0.1\") (port %u))\n"
		 "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
		 "  (point \"counter\" (id (modbus (holding 0)) (mqtt \"/counter\")) (type u16) (static 7) readable))",
		 (unsigned)broker.port);
	ctx = load(text, error, sizeof(error));
	ASSERT_MSG(ctx != NULL, "%s", error);
	DEFER(ts_defer_destroy, &ctx);

	ASSERT_MSG(wait_publish(ctx, &broker, counter_topic(&broker, topic, sizeof(topic)), "7", WAIT_MS),
		   "no publish");
}

TEST(MqttErrorFaultSuppressesThePublish)
{
	broker_t	broker;
	elk_t*		ctx;
	elk_device_t*	dev;
	char		topic[160];

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"counter\" (id (modbus (holding 0)) (mqtt \"/counter\")) (type u16) (ramp (from 0) (to 2) (step 1) (every-ms 100))\n"
			    "         readable))");
	DEFER(ts_defer_destroy, &ctx);
	dev = elk_find_device(ctx, 1);
	ASSERT(dev != NULL);
	{
		elk_fault_t fault = { .percent = 100 };

		ASSERT_EQ(elk_device_set_fault(dev, ELK_FAULT_ERROR, &fault), ELK_OK);
	}

	/* The CONNACK is accepted, but every publish of the connect and the ramp is suppressed. */
	{
		u64	deadline = os_now_ms() + 600;

		while (os_now_ms() < deadline)
			(void)elk_step(ctx, 5);
	}
	ASSERT(atomic_load(&broker.connected));
	ASSERT_EQ(atomic_load(&broker.records), 0);

	ASSERT_EQ(elk_device_clear_fault(dev, ELK_FAULT_ERROR), ELK_OK);
	counter_topic(&broker, topic, sizeof(topic));
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "1", WAIT_MS), "no publish after clearing the fault");
}

/* Distinct topics among the publishes recorded so far. */
static u32
distinct_topics(broker_t* b)
{
	u32	n = atomic_load(&b->records);
	u32	distinct = 0;

	for (u32 i = 0; i < n; i++)
	{
		bool	seen = false;

		for (u32 j = 0; j < i && !seen; j++)
			seen = strcmp(b->topics[i], b->topics[j]) == 0;
		distinct += !seen;
	}
	return distinct;
}

TEST(MqttPublishesEveryPointBeyondOneQueue)
{
	enum { POINTS = 40 };
	broker_t	broker;
	elk_t*		ctx;
	char		device[6000];
	u32		len;
	u64		deadline;

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	len = (u32)snprintf(device, sizeof(device), "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n");
	for (u32 i = 0; i < POINTS; i++)
		len += (u32)snprintf(device + len, sizeof(device) - len,
				     "  (point \"p%u\" (id (modbus (holding %u)) (mqtt \"/p%u\")) (type u16) (static %u) readable)\n",
				     i, i, i, 100 + i);
	snprintf(device + len, sizeof(device) - len, ")");
	ctx = start_context(&broker, device);
	DEFER(ts_defer_destroy, &ctx);

	/* The connect reports all 40 points at once: more than the medium's queue holds. The rest
	 * go out as soon as the queue drained, not at the next keep-alive or frame deadline. */
	deadline = os_now_ms() + WAIT_MS;
	while (atomic_load(&broker.records) == 0 &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 5);
	ASSERT(atomic_load(&broker.records) > 0);
	deadline = os_now_ms() + 900;
	while (distinct_topics(&broker) < POINTS &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 1000);
	ASSERT_EQ(distinct_topics(&broker), (u32)POINTS);
	ASSERT_EQ(atomic_load(&broker.records), (u32)POINTS);
}

TEST(MqttDelayFaultHoldsEveryChangedPoint)
{
	broker_t	broker;
	elk_t*		ctx;
	char		topic[160];
	u64		deadline;
	u64		connected_at;

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (fault (kind delay) (delay-ms 300))\n"
			    "  (point \"a\" (id (modbus (holding 0)) (mqtt \"/a\")) (type u16) (static 1) readable)\n"
			    "  (point \"b\" (id (modbus (holding 1)) (mqtt \"/b\")) (type u16) (static 2) readable)\n"
			    "  (point \"c\" (id (modbus (holding 2)) (mqtt \"/c\")) (type u16) (static 3) readable))");
	DEFER(ts_defer_destroy, &ctx);

	deadline = os_now_ms() + WAIT_MS;
	while (!atomic_load(&broker.connected) &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 5);
	ASSERT(atomic_load(&broker.connected));
	connected_at = os_now_ms();

	/* All three changes of the connect are held, none replaces another; the publisher wakes
	 * for the held frames itself (long step waits), and none goes out before its delay. */
	deadline = connected_at + WAIT_MS;
	while (atomic_load(&broker.records) < 3 &&
	       os_now_ms() < deadline)
	{
		(void)elk_step(ctx, 1000);
		if (atomic_load(&broker.records) == 0)
			ASSERT_MSG(os_now_ms() - connected_at < 900, "the held publishes are late");
	}
	ASSERT_EQ(atomic_load(&broker.records), 3);
	ASSERT(os_now_ms() - connected_at >= 250);
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/a", (unsigned)broker.port);
	ASSERT(wait_publish(ctx, &broker, topic, "1", 0));
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/b", (unsigned)broker.port);
	ASSERT(wait_publish(ctx, &broker, topic, "2", 0));
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/c", (unsigned)broker.port);
	ASSERT(wait_publish(ctx, &broker, topic, "3", 0));
}

TEST(MqttPublishesPointsAndDevicesAddedLater)
{
	broker_t	broker;
	elk_t*		ctx;
	elk_device_t*	dev;
	elk_device_t*	late = NULL;
	char		topic[160];
	elk_point_t	pt = { .id = { .modbus = { .space = ELK_HOLDING, .address = 5 }, .mqtt = "/late" },
			       .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC, .value.as_u16 = 42 };

	ASSERT(broker_start(&broker));
	DEFER(broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"counter\" (id (modbus (holding 0)) (mqtt \"/counter\")) (type u16) (static 7) readable))");
	DEFER(ts_defer_destroy, &ctx);
	ASSERT(wait_publish(ctx, &broker, counter_topic(&broker, topic, sizeof(topic)), "7", WAIT_MS));

	/* A point of a watched device and a whole new device, both after the first publish. */
	dev = elk_find_device(ctx, 1);
	ASSERT(dev != NULL);
	ASSERT_EQ(elk_device_add_point(dev, &pt), ELK_OK);
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 }, .mqtt = "/pump" },
				 "pump", &late), ELK_OK);
	pt.id.mqtt = "/speed";
	pt.value.as_u16   = 9;
	ASSERT_EQ(elk_device_add_point(late, &pt), ELK_OK);

	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/late", (unsigned)broker.port);
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "42", WAIT_MS), "the late point is not published");
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/pump/speed", (unsigned)broker.port);
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "9", WAIT_MS), "the late device is not published");
	/* What was reported already is not published again. */
	ASSERT_EQ(atomic_load(&broker.records), 3);
}

TEST(MqttTopicsThatPublishAtOnePlaceAreRefused)
{
	static const struct { const char* text; const char* error; } CASES[] = {
		{ "(device \"d\" (id (modbus 1) (mqtt \"/d\"))\n"
		  "  (point \"a\" (id (modbus (holding 0)) (mqtt \"/t\")) (static 1))\n"
		  "  (point \"b\" (id (modbus (holding 1)) (mqtt \"t\")) (static 1)))",
		  "point 'b': another point of the device publishes this mqtt topic" },
		{ "(device \"x\" (id (modbus 1) (mqtt \"/a\"))\n"
		  "  (point \"p\" (id (modbus (holding 0)) (mqtt \"/b/c\")) (static 1)))\n"
		  "(device \"y\" (id (modbus 2) (mqtt \"a/b\"))\n"
		  "  (point \"q\" (id (modbus (holding 0)) (mqtt \"c\")) (static 1)))",
		  "devices 'x' and 'y' publish the same mqtt topic 'a/b/c'" },
	};
	elk_t*	ctx = NULL;

	for (u32 i = 0; i < (u32)ARRAY_COUNT(CASES); i++)
	{
		test_case = CASES[i].text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config_text(ctx, CASES[i].text), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), CASES[i].error) != NULL,
			   "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;

	/* A second file is checked against the devices the context has. */
	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_load_config_text(ctx, "(device \"x\" (id (modbus 1) (mqtt \"/a\"))\n"
				       "  (point \"p\" (id (modbus (holding 0)) (mqtt \"/b\")) (static 1)))"), ELK_OK);
	ASSERT_EQ(elk_load_config_text(ctx, "(device \"y\" (id (modbus 2) (mqtt \"a/\"))\n"
				       "  (point \"q\" (id (modbus (holding 0)) (mqtt \"b\")) (static 1)))"), ELK_ERR_CONFIG);
	ASSERT_MSG(strstr(elk_last_error(ctx), "publish the same mqtt topic 'a/b'") != NULL, "got: %s", elk_last_error(ctx));
}

TEST(MqttApiRefusesTopicsThatPublishAtOnePlace)
{
	elk_device_t*	a = NULL;
	elk_device_t*	b = NULL;
	elk_point_t	pt = { .id = { .modbus = { .space = ELK_HOLDING, .address = 0 }, .mqtt = "/t" },
			       .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC };

	/* No prefix yet: the topics of one device still may not collide. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "a", &a), ELK_OK);
	ASSERT_EQ(elk_device_add_point(a, &pt), ELK_OK);
	pt.id.modbus.address = 1;
	pt.id.mqtt = "t";
	ASSERT_EQ(elk_device_add_point(a, &pt), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "publishes this mqtt topic") != NULL, "got: %s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_device_set_mqtt_prefix(a, "/x"), ELK_OK);

	/* Another device: its point would publish at x/t once its prefix is x. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 } }, "b", &b), ELK_OK);
	pt.id.mqtt = "/t";
	ASSERT_EQ(elk_device_add_point(b, &pt), ELK_OK);
	ASSERT_EQ(elk_device_set_mqtt_prefix(b, "x/"), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "same mqtt topic 'x/t'") != NULL, "got: %s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_device_set_mqtt_prefix(b, "/y"), ELK_OK);
	pt.id.modbus.address = 2;
	pt.id.mqtt = "../t";
	ASSERT_EQ(elk_device_add_point(b, &pt), ELK_OK);
	ASSERT_EQ(elk_device_set_mqtt_prefix(a, "y"), ELK_ERR_INVALID);
}

TEST(MqttRemoteIsNoModbusTarget)
{
	static const char* const DEVICES[] = {
		"(device \"g\" (id (modbus 1)) (gateway \"broker\"))",
		"(device \"d\" (id (modbus 1))\n"
		"  (point \"p\" (id (modbus (holding 0))) (static 1) (on-read (remote-write \"broker\" (holding 0) 1))))",
		"(device \"d\" (id (modbus 1))\n"
		"  (point \"p\" (id (modbus (holding 0))) (static 1) (on-read (remote-read \"broker\" (holding 0) (into self)))))",
	};
	elk_t*		ctx = NULL;
	elk_device_t*	dev = NULL;
	char		text[600];

	for (u32 i = 0; i < (u32)ARRAY_COUNT(DEVICES); i++)
	{
		snprintf(text, sizeof(text), "(remote \"broker\" (transport mqtt))\n%s", DEVICES[i]);
		test_case = text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config_text(ctx, text), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), "mqtt publisher") != NULL, "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;

	/* A remote of an earlier file, and the C calls. */
	ASSERT_EQ(elk_create(&ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_load_config_text(ctx, "(remote \"broker\" (transport mqtt))\n(device \"d\" (id (modbus 1)))"), ELK_OK);
	ASSERT_EQ(elk_load_config_text(ctx, DEVICES[0]), ELK_ERR_CONFIG);
	ASSERT_MSG(strstr(elk_last_error(ctx), "mqtt publisher") != NULL, "got: %s", elk_last_error(ctx));
	ASSERT_EQ(elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 } }, "g", &dev), ELK_OK);
	ASSERT_EQ(elk_device_set_gateway(dev, "broker", 0), ELK_ERR_INVALID);
	ASSERT_EQ(ts_remote_write16(ctx, "broker", 1, ELK_HOLDING, 0, 1), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ctx), "mqtt publisher") != NULL, "got: %s", elk_last_error(ctx));
}

TEST(MqttConfigRejectsModbusClientOptions)
{
	static const struct { const char* text; const char* error; } CASES[] = {
		{ "(remote \"b\" (transport mqtt) (unit-id 1))\n(device \"d\" (id (modbus 1)))",
		  "unit-id is not valid for the mqtt transport" },
		{ "(remote \"b\" (transport mqtt) (timeout-ms 500))\n(device \"d\" (id (modbus 1)))",
		  "timeout-ms is not valid for the mqtt transport" },
		{ "(remote \"b\" (transport mqtt) (tls))\n(device \"d\" (id (modbus 1)))",
		  "tls is not valid for the mqtt transport" },
		{ "(remote \"b\" (transport mqtt) (address \"broker.example\"))\n(device \"d\" (id (modbus 1)))",
		  "must be an IP address" },
		{ "(remote \"b\" (transport mqtt) (password \"x\"))\n(device \"d\" (id (modbus 1)))",
		  "password needs a user name" },
		{ "(remote \"b\" (transport mqtt) (username \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\"))\n(device \"d\" (id (modbus 1)))",
		  "at most 127 bytes" },
		{ "(remote \"m\" (transport tcp) (port 502) (username \"u\"))\n(device \"d\" (id (modbus 1)))",
		  "username is only valid for the mqtt transport" },
		{ "(remote \"m\" (transport tcp) (port 502) (retain #t))\n(device \"d\" (id (modbus 1)))",
		  "retain is only valid for the mqtt transport" },
		{ "(endpoint \"ep\" (transport mqtt))\n(device \"d\" (id (modbus 1)))",
		  "mqtt" },
	};
	elk_t*	ctx = NULL;

	for (u32 i = 0; i < (u32)ARRAY_COUNT(CASES); i++)
	{
		test_case = CASES[i].text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config_text(ctx, CASES[i].text), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), CASES[i].error) != NULL,
			   "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;
}
