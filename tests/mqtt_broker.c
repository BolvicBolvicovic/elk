/* The MQTT broker server (mqtt/broker_server over the TCP stream medium): the sessions of raw client
 * sockets. The broker steps on its own thread, the test is the client and speaks MQTT bytes with the
 * codec of util/mqtt_wire. */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include "device/device.h"
#include "device/encode.h"
#include "device/fault.h"
#include "mqtt/broker_server.h"
#include "mqtt/mqtt_write.h"
#include "os/os_time.h"
#include "util/mqtt_wire.h"
#include "util/step.h"
#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#if WITH_TLS
#include "tests/tests_utils/tls_client.h"
#endif

enum
{
	WAIT_MS = 3000,
};

typedef struct
{
	mqtt_broker_server_t	server;
	pthread_t		thread;
	bool			running;
	u16			port;
} broker_t;

/* recv() that does not wait, without MSG_DONTWAIT (Windows has none): -1 when there is nothing to read. */
static ssize_t
recv_now(int fd, void* buf, size_t len)
{
	struct pollfd	p = { .fd = fd, .events = POLLIN };

	return poll(&p, 1, 0) > 0 ? recv(fd, buf, len, 0) : -1;
}

static void*
broker_main(void* arg)
{
	broker_t*	b = arg;

	while (mqtt_broker_server_step(&b->server, 20) == STEP_CONTINUE)
		;
	return NULL;
}

/* Stops the thread and closes the server; idempotent. The counters are final afterwards. */
static void
broker_stop(void* arg)
{
	broker_t*	b = arg;

	if (!b->running)
		return;
	mqtt_broker_server_stop(&b->server);
	pthread_join(b->thread, NULL);
	mqtt_broker_server_close(&b->server);
	b->running = false;
}

static bool
broker_start_with(broker_t* b, const mqtt_broker_server_options_t* options)
{
	memset(b, 0, sizeof(*b));
	if (mqtt_broker_server_init(&b->server, options) != ELK_OK)
		return false;
	b->port    = mqtt_broker_server_port(&b->server);
	b->running = pthread_create(&b->thread, NULL, broker_main, b) == 0;
	return b->running;
}

static bool
broker_start(broker_t* b, const char* username, const char* password)
{
	mqtt_broker_server_options_t o = { .address = "127.0.0.1", .port = 0 };

	o.broker.username = username;
	o.broker.password = password;
	o.broker.connect_timeout_ms = 300;
	return broker_start_with(b, &o);
}

static int
connect_to(broker_t* b)
{
	return ts_connect_loopback(b->port, AF_INET, WAIT_MS);
}

/* Reads one whole packet; false on a timeout or a closed connection. Packets here are under 128 bytes. */
static bool
recv_packet(int fd, u8* buf, u32* len)
{
	if (!ts_recv_exact(fd, buf, 2, WAIT_MS) ||
	    buf[1] >= 128 ||
	    !ts_recv_exact(fd, buf + 2, buf[1], WAIT_MS))
		return false;
	*len = 2u + buf[1];
	return true;
}

/* Reads until the broker closes (or resets) the connection; false when it stays open for @p ms. */
static bool
wait_closed(int fd, u32 ms)
{
	u8	byte[64];

	ts_set_recv_timeout(fd, ms);
	for (;;)
	{
		ssize_t	got = recv(fd, byte, sizeof(byte), 0);

		if (got == 0)
			return true;
		if (got < 0)
			return errno == ECONNRESET;	/* closed with our bytes unread: the stack resets */
	}
}

/* CONNECT with the client builder; returns the CONNACK return code, or -1 when there is no CONNACK. */
static int
connect_as(int fd, const char* id, const char* user, const char* pass, u16 keepalive)
{
	u8	frame[MQTT_CONNECT_MAX];
	u8	reply[8];
	u32	len = mqtt_connect_frame(frame, sizeof(frame), id, user, pass, keepalive, NULL, NULL, false);

	ASSERT(len > 0);
	ASSERT(ts_send_socket(fd, frame, len));
	if (!recv_packet(fd, reply, &len) ||
	    len != 4 ||
	    reply[0] != MQTT_CONNACK ||
	    reply[1] != 2 ||
	    reply[2] != 0)
		return -1;
	return reply[3];
}

/* One PINGREQ and its PINGRESP: the session is alive. */
static bool
ping(int fd)
{
	static const u8	req[] = { MQTT_PINGREQ, 0 };
	u8		reply[8];
	u32		len = 0;

	return ts_send_socket(fd, req, sizeof(req)) &&
	       recv_packet(fd, reply, &len) &&
	       len == 2 &&
	       reply[0] == MQTT_PINGRESP;
}

/* SUBSCRIBE of one filter; returns its SUBACK return code, or -1 when there is no answer. */
static int
subscribe(int fd, u16 id, const char* filter)
{
	u8	frame[300];
	u8	reply[8];
	u32	len = mqtt_subscribe_frame(frame, sizeof(frame), id, filter, false);

	if (!ts_send_socket(fd, frame, len) ||
	    !recv_packet(fd, reply, &len) ||
	    len != 5 ||
	    reply[0] != MQTT_SUBACK ||
	    ((reply[2] << 8) | reply[3]) != id)
		return -1;
	return reply[4];
}

TEST(MqttBrokerAcceptsAConnectAndAnswersPings)
{
	broker_t	b;
	int		fd = -1;
	static const u8	bye[] = { MQTT_DISCONNECT, 0 };

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT(fd >= 0);
	ASSERT_EQ(connect_as(fd, "plant-1", NULL, NULL, 30), 0);
	ASSERT(ping(fd));
	ASSERT(ping(fd));
	ASSERT(ts_send_socket(fd, bye, sizeof(bye)));
	ASSERT(wait_closed(fd, WAIT_MS));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.connects, 1);
}

TEST(MqttBrokerRefusesWhatItCannotServeWithTheRightCode)
{
	broker_t	b;
	int		fd = -1;
	/* level 3 (an unsupported protocol level), clean session, client id "c" */
	static const u8	level3[] = { MQTT_CONNECT, 13, 0, 4, 'M', 'Q', 'T', 'T', 3, 0x02, 0, 10, 0, 1, 'c' };
	/* level 4 with CleanSession=0 and no client id */
	static const u8	persistent[] = { MQTT_CONNECT, 12, 0, 4, 'M', 'Q', 'T', 'T', 4, 0x00, 0, 10, 0, 0 };
	char		long_id[MQTT_ID_MAX + 2];
	u8		reply[8];
	u32		len = 0;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));

	fd = connect_to(&b);
	ASSERT(ts_send_socket(fd, level3, sizeof(level3)));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(reply[0], MQTT_CONNACK);
	ASSERT_EQ(reply[3], 1);
	ASSERT(wait_closed(fd, WAIT_MS));
	ts_defer_close_fd(&fd);

	fd = connect_to(&b);
	ASSERT(ts_send_socket(fd, persistent, sizeof(persistent)));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(reply[3], 2);
	ASSERT_EQ(reply[2], 0);			/* session-present is always 0 */
	ASSERT(wait_closed(fd, WAIT_MS));
	ts_defer_close_fd(&fd);

	/* the builder refuses an id longer than MQTT_ID_MAX: build the packet by hand */
	memset(long_id, 'x', MQTT_ID_MAX + 1);
	long_id[MQTT_ID_MAX + 1] = '\0';
	{
		u8	frame[128];
		u32	n = 0;

		frame[n++] = MQTT_CONNECT;
		frame[n++] = (u8)(10 + 2 + MQTT_ID_MAX + 1);
		frame[n++] = 0;
		frame[n++] = 4;
		memcpy(frame + n, "MQTT", 4);
		n += 4;
		frame[n++] = 4;
		frame[n++] = 0x02;
		frame[n++] = 0;
		frame[n++] = 10;
		mqtt_string(frame, &n, long_id, MQTT_ID_MAX + 1);
		fd = connect_to(&b);
		ASSERT(ts_send_socket(fd, frame, n));
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(reply[3], 2);
		ASSERT(wait_closed(fd, WAIT_MS));
	}
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.refused, 3);
	ASSERT_EQ(b.server.adapter.connects, 0);
}

TEST(MqttBrokerChecksItsLogin)
{
	broker_t	b;
	int		fd = -1;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, "operator", "s3cret"));
	{
		static const struct { const char* user; const char* pass; int code; } cases[] = {
			{ NULL, NULL, 4 },			/* no login */
			{ "operator", NULL, 4 },		/* no password */
			{ "operator", "wrong", 4 },
			{ "operator", "s3cret-and-more", 4 },
			{ "other", "s3cret", 4 },
			{ "operator", "s3cret", 0 },
		};

		for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		{
			fd = connect_to(&b);
			ASSERT(fd >= 0);
			ASSERT_MSG(connect_as(fd, "c", cases[i].user, cases[i].pass, 0) == cases[i].code,
				   "case %u", i);
			if (cases[i].code != 0)
				ASSERT(wait_closed(fd, WAIT_MS));
			else
				ASSERT(ping(fd));
			ts_defer_close_fd(&fd);
		}
	}
	broker_stop(&b);

	/* a broker without a login accepts a client that sends one */
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "c", "anyone", "anything", 0), 0);
}

TEST(MqttBrokerGivesAnEmptyClientIdOneAndKeepsThoseSessionsApart)
{
	broker_t	b;
	int		first = -1;
	int		second = -1;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &first);
	DEFER(ts_defer_close_fd, &second);
	ASSERT(broker_start(&b, NULL, NULL));
	first = connect_to(&b);
	second = connect_to(&b);
	ASSERT_EQ(connect_as(first, "", NULL, NULL, 0), 0);
	ASSERT_EQ(connect_as(second, "", NULL, NULL, 0), 0);
	ASSERT(ping(first));			/* the second one did not take its place */
	ASSERT(ping(second));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.takeovers, 0);
}

TEST(MqttBrokerClosesTheOlderSessionOfAReusedClientId)
{
	broker_t	b;
	int		older = -1;
	int		newer = -1;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &older);
	DEFER(ts_defer_close_fd, &newer);
	ASSERT(broker_start(&b, NULL, NULL));
	older = connect_to(&b);
	ASSERT_EQ(connect_as(older, "same", NULL, NULL, 0), 0);
	newer = connect_to(&b);
	ASSERT_EQ(connect_as(newer, "same", NULL, NULL, 0), 0);
	ASSERT(wait_closed(older, WAIT_MS));
	ASSERT(ping(newer));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.takeovers, 1);
}

TEST(MqttBrokerClosesOnBreakingTheSessionRules)
{
	static const u8	ping_req[] = { MQTT_PINGREQ, 0 };
	static const u8	bad_length[] = { MQTT_PINGREQ, 0x80, 0x80, 0x80, 0x80, 0x01 };
	static const u8	connack_from_client[] = { MQTT_CONNACK, 2, 0, 0 };
	static const u8	puback_from_client[] = { MQTT_PUBACK, 2, 0, 1 };
	static const u8	ping_with_body[] = { MQTT_PINGREQ, 1, 0 };
	static const u8	bad_connect[] = { MQTT_CONNECT, 3, 0, 1, 'M' };
	broker_t	b;
	int		fd = -1;
	u8		frame[MQTT_CONNECT_MAX];
	u32		len;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));

	/* a packet before CONNECT */
	fd = connect_to(&b);
	ASSERT(ts_send_socket(fd, ping_req, sizeof(ping_req)));
	ASSERT(wait_closed(fd, WAIT_MS));
	ts_defer_close_fd(&fd);

	/* a malformed CONNECT */
	fd = connect_to(&b);
	ASSERT(ts_send_socket(fd, bad_connect, sizeof(bad_connect)));
	ASSERT(wait_closed(fd, WAIT_MS));
	ts_defer_close_fd(&fd);

	/* a second CONNECT */
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "c", NULL, NULL, 0), 0);
	len = mqtt_connect_frame(frame, sizeof(frame), "c", NULL, NULL, 0, NULL, NULL, false);
	ASSERT(ts_send_socket(fd, frame, len));
	ASSERT(wait_closed(fd, WAIT_MS));
	ts_defer_close_fd(&fd);

	/* a remaining length of more than four bytes */
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "c", NULL, NULL, 0), 0);
	ASSERT(ts_send_socket(fd, bad_length, sizeof(bad_length)));
	ASSERT(wait_closed(fd, WAIT_MS));
	ts_defer_close_fd(&fd);

	/* packets only a server may send, and a PINGREQ with a body */
	for (u32 i = 0; i < 3; i++)
	{
		const u8*	packet = i == 0 ? connack_from_client : i == 1 ? puback_from_client : ping_with_body;
		u32		n = i == 2 ? sizeof(ping_with_body) : 4;

		fd = connect_to(&b);
		ASSERT_EQ(connect_as(fd, "c", NULL, NULL, 0), 0);
		ASSERT(ts_send_socket(fd, packet, n));
		ASSERT_MSG(wait_closed(fd, WAIT_MS), "packet %u", i);
		ts_defer_close_fd(&fd);
	}
}

TEST(MqttBrokerClosesAConnectionThatNeverSendsConnect)
{
	broker_t	b;
	int		fd = -1;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));	/* the test broker waits 300 ms */
	fd = connect_to(&b);
	ASSERT(fd >= 0);
	ASSERT(wait_closed(fd, WAIT_MS));
}

TEST(MqttBrokerClosesAClientThatOutlivesItsKeepAlive)
{
	broker_t	b;
	int		silent = -1;
	int		pinging = -1;
	u64		start;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &silent);
	DEFER(ts_defer_close_fd, &pinging);
	ASSERT(broker_start(&b, NULL, NULL));
	silent  = connect_to(&b);
	pinging = connect_to(&b);
	ASSERT_EQ(connect_as(silent, "silent", NULL, NULL, 1), 0);	/* 1 s keep-alive: closed after 1.5 s */
	ASSERT_EQ(connect_as(pinging, "pinging", NULL, NULL, 1), 0);
	start = os_now_ms();
	while (os_now_ms() - start < 2000)
	{
		ASSERT(ping(pinging));
		usleep(300 * 1000);
	}
	ASSERT(wait_closed(silent, WAIT_MS));
	ASSERT(ping(pinging));			/* its pings kept it alive */
}

TEST(MqttBrokerKeepsFiltersAndAnswersEachWithItsOwnCode)
{
	broker_t	b;
	int		fd = -1;
	u8		frame[512];
	u8		reply[16];
	u32		len;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "sub", NULL, NULL, 0), 0);

	/* one SUBSCRIBE of three filters: good, a # that is not last, a plain # */
	{
		u32	n = 0;

		frame[n++] = MQTT_SUBSCRIBE;
		frame[n++] = 0;
		frame[n++] = 0;
		frame[n++] = 7;
		mqtt_string(frame, &n, "boiler/+", 8);
		frame[n++] = 1;				/* QoS 1 asked, and granted */
		mqtt_string(frame, &n, "a/#/c", 5);
		frame[n++] = 0;
		mqtt_string(frame, &n, "#", 1);
		frame[n++] = 0;
		frame[1] = (u8)(n - 2);
		ASSERT(ts_send_socket(fd, frame, n));
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(len, 7);
		ASSERT_EQ(reply[0], MQTT_SUBACK);
		ASSERT_EQ(reply[3], 7);
		ASSERT_EQ(reply[4], 1);
		ASSERT_EQ(reply[5], 0x80);
		ASSERT_EQ(reply[6], 0);
	}
	/* the table holds 16: two are taken, a repeated filter takes no room, the 17th is refused */
	ASSERT_EQ(subscribe(fd, 8, "boiler/+"), 0);
	for (u32 i = 0; i < MQTT_BROKER_FILTERS - 2; i++)
	{
		char	filter[32];

		snprintf(filter, sizeof(filter), "t/%u", i);
		ASSERT_MSG(subscribe(fd, (u16)(10 + i), filter) == 0, "filter %u", i);
	}
	ASSERT_EQ(subscribe(fd, 40, "one/too/many"), 0x80);
	/* UNSUBSCRIBE frees a place, and an unknown filter is still answered */
	len = mqtt_subscribe_frame(frame, sizeof(frame), 41, "t/0", true);
	ASSERT(ts_send_socket(fd, frame, len));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(len, 4);
	ASSERT_EQ(reply[0], MQTT_UNSUBACK);
	ASSERT_EQ(reply[3], 41);
	ASSERT_EQ(subscribe(fd, 42, "one/more"), 0);
	len = mqtt_subscribe_frame(frame, sizeof(frame), 43, "never/subscribed", true);
	ASSERT(ts_send_socket(fd, frame, len));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(reply[0], MQTT_UNSUBACK);
	ASSERT(ping(fd));
}

TEST(MqttBrokerAcknowledgesEveryQosAndDropsWhatIsNoPoint)
{
	broker_t	b;
	int		fd = -1;
	u8		frame[64];
	u8		reply[16];
	u32		len;
	/* QoS 1, id 0x0102, topic "a/b", payload "7" */
	static const u8	qos1[] = { MQTT_PUBLISH | 0x02, 8, 0, 3, 'a', '/', 'b', 1, 2, '7' };
	/* QoS 2 */
	static const u8	qos2[] = { MQTT_PUBLISH | 0x04, 8, 0, 3, 'a', '/', 'b', 1, 2, '7' };
	/* a wildcard in the topic of a PUBLISH */
	static const u8	wildcard[] = { MQTT_PUBLISH, 5, 0, 3, 'a', '/', '#' };

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "pub", NULL, NULL, 0), 0);

	len = mqtt_publish_frame(frame, sizeof(frame), "a/b", (const u8*)"7", 1, false);
	ASSERT(ts_send_socket(fd, frame, len));		/* QoS 0: no answer, so the next packet is the PINGRESP */
	ASSERT(ping(fd));
	ASSERT(ts_send_socket(fd, qos1, sizeof(qos1)));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(len, 4);
	ASSERT_EQ(reply[0], MQTT_PUBACK);
	ASSERT_EQ(reply[2], 1);
	ASSERT_EQ(reply[3], 2);
	ts_defer_close_fd(&fd);

	/* QoS 2: PUBREC, and PUBCOMP to the PUBREL; a repeated PUBLISH of the same id is answered again */
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "pub2", NULL, NULL, 0), 0);
	{
		static const u8	pubrel[] = { MQTT_PUBREL, 2, 1, 2 };

		ASSERT(ts_send_socket(fd, qos2, sizeof(qos2)));
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(len, 4);
		ASSERT_EQ(reply[0], MQTT_PUBREC);
		ASSERT_EQ(reply[3], 2);
		ASSERT(ts_send_socket(fd, qos2, sizeof(qos2)));
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(reply[0], MQTT_PUBREC);
		ASSERT(ts_send_socket(fd, pubrel, sizeof(pubrel)));
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(reply[0], MQTT_PUBCOMP);
		ASSERT_EQ(reply[3], 2);
		ASSERT(ts_send_socket(fd, pubrel, sizeof(pubrel)));		/* PUBCOMP answers a PUBREL it does not know too */
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(reply[0], MQTT_PUBCOMP);
	}
	ts_defer_close_fd(&fd);

	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "pub3", NULL, NULL, 0), 0);
	ASSERT(ts_send_socket(fd, wildcard, sizeof(wildcard)));
	ASSERT(wait_closed(fd, WAIT_MS));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.publishes_in, 4);			/* every PUBLISH packet, the repeat of the QoS 2 id included */
	ASSERT_EQ(b.server.adapter.writes[MQTT_WRITE_UNKNOWN_TOPIC], 3);	/* this broker has no device: nothing is a point */
}

TEST(MqttBrokerRelaysWhatIsNoPointToEveryMatchingSubscriber)
{
	broker_t	b;
	int		pub = -1;
	int		sub = -1;
	u8		frame[64];
	u8		reply[64];
	u32		len;
	u32		n;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &pub);
	DEFER(ts_defer_close_fd, &sub);
	ASSERT(broker_start(&b, NULL, NULL));
	pub = connect_to(&b);
	sub = connect_to(&b);
	ASSERT_EQ(connect_as(pub, "pub", NULL, NULL, 0), 0);
	ASSERT_EQ(connect_as(sub, "sub", NULL, NULL, 0), 0);
	ASSERT_EQ(subscribe(sub, 1, "a/+"), 0);
	ASSERT_EQ(subscribe(pub, 2, "#"), 0);

	/* A $ topic is the broker's own and is not relayed: the next packet of each is that of "a/b" */
	len = mqtt_publish_frame(frame, sizeof(frame), "$x/b", (const u8*)"1", 1, false);
	ASSERT(ts_send_socket(pub, frame, len));
	len = mqtt_publish_frame(frame, sizeof(frame), "a/b", (const u8*)"hello", 5, true);
	ASSERT(ts_send_socket(pub, frame, len));
	for (u32 i = 0; i < 2; i++)
	{
		ASSERT(recv_packet(i ? pub : sub, reply, &n));
		ASSERT_EQ(n, len);
		ASSERT_EQ(reply[0], MQTT_PUBLISH);	/* QoS 0, the retain flag is not forwarded */
		ASSERT(memcmp(reply + 1, frame + 1, len - 1) == 0);
	}
	ASSERT(ping(sub));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.relayed, 2);
	ASSERT_EQ(b.server.adapter.relay_dropped, 0);
}

TEST(MqttBrokerRetainsWhatIsNoPointForLaterSubscribers)
{
	broker_t	b;
	int		pub = -1;
	int		sub = -1;
	u8		frame[64];
	u8		reply[64];
	u32		len;
	u32		n;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &pub);
	DEFER(ts_defer_close_fd, &sub);
	ASSERT(broker_start(&b, NULL, NULL));
	pub = connect_to(&b);
	ASSERT_EQ(connect_as(pub, "pub", NULL, NULL, 0), 0);
	len = mqtt_publish_frame(frame, sizeof(frame), "a/b", (const u8*)"one", 3, true);
	ASSERT(ts_send_socket(pub, frame, len));
	len = mqtt_publish_frame(frame, sizeof(frame), "a/b", (const u8*)"two", 3, true);
	ASSERT(ts_send_socket(pub, frame, len));	/* replaces the first */
	ASSERT(ping(pub));

	sub = connect_to(&b);
	ASSERT_EQ(connect_as(sub, "sub", NULL, NULL, 0), 0);
	ASSERT_EQ(subscribe(sub, 1, "a/#"), 0);
	ASSERT(recv_packet(sub, reply, &n));
	ASSERT_EQ(n, len);
	ASSERT_EQ(reply[0], MQTT_PUBLISH | 1);		/* with the retain flag */
	ASSERT(memcmp(reply + 1, frame + 1, len - 1) == 0);
	ASSERT(ping(sub));

	/* an empty retained payload forgets the topic; it is still relayed to who listens now */
	len = mqtt_publish_frame(frame, sizeof(frame), "a/b", (const u8*)"", 0, true);
	ASSERT(ts_send_socket(pub, frame, len));
	ASSERT(recv_packet(sub, reply, &n));
	ASSERT_EQ(n, len);
	ASSERT_EQ(reply[0], MQTT_PUBLISH);
	ASSERT_EQ(subscribe(sub, 2, "a/b"), 0);
	ASSERT(ping(sub));		/* nothing retained comes first */
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.stored_dropped, 0);
}

TEST(MqttBrokerPublishesTheWillUnlessTheClientDisconnects)
{
	broker_t	b;
	int		sub = -1;
	int		gone = -1;
	int		polite = -1;
	u8		frame[MQTT_CONNECT_MAX];
	u8		reply[64];
	static const u8	bye[] = { MQTT_DISCONNECT, 0 };
	u32		len;
	u32		n;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &sub);
	DEFER(ts_defer_close_fd, &gone);
	DEFER(ts_defer_close_fd, &polite);
	ASSERT(broker_start(&b, NULL, NULL));
	sub = connect_to(&b);
	ASSERT_EQ(connect_as(sub, "sub", NULL, NULL, 0), 0);
	ASSERT_EQ(subscribe(sub, 1, "will/#"), 0);

	/* a clean goodbye: no will */
	polite = connect_to(&b);
	len = mqtt_connect_frame(frame, sizeof(frame), "polite", NULL, NULL, 0, "will/polite", "bye", false);
	ASSERT(ts_send_socket(polite, frame, len));
	ASSERT(recv_packet(polite, reply, &n));
	ASSERT(ts_send_socket(polite, bye, sizeof(bye)));
	ASSERT(wait_closed(polite, WAIT_MS));

	gone = connect_to(&b);
	len = mqtt_connect_frame(frame, sizeof(frame), "gone", NULL, NULL, 0, "will/gone", "offline", true);
	ASSERT(ts_send_socket(gone, frame, len));
	ASSERT(recv_packet(gone, reply, &n));
	ts_defer_close_fd(&gone);		/* the connection just ends */
	ASSERT(recv_packet(sub, reply, &n));
	ASSERT_EQ(reply[0], MQTT_PUBLISH);
	ASSERT_EQ(n, 2 + 2 + 9 + 7);
	ASSERT(memcmp(reply + 4, "will/goneoffline", 16) == 0);
	broker_stop(&b);
}

TEST(MqttBrokerPublishesItsStatusTopics)
{
	broker_t	b;
	int		fd = -1;
	int		all = -1;
	u8		reply[128];
	u32		n;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	DEFER(ts_defer_close_fd, &all);
	ASSERT(broker_start(&b, NULL, NULL));
	all = connect_to(&b);
	ASSERT_EQ(connect_as(all, "all", NULL, NULL, 0), 0);
	ASSERT_EQ(subscribe(all, 1, "#"), 0);
	ASSERT(ping(all));		/* # matches no $ topic */

	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "sys", NULL, NULL, 0), 0);
	ASSERT_EQ(subscribe(fd, 1, "$SYS/broker/clients/connected"), 0);
	ASSERT(recv_packet(fd, reply, &n));
	ASSERT_EQ(reply[0], MQTT_PUBLISH | 1);
	ASSERT_EQ(n, 2 + 2 + 29 + 1);
	ASSERT(memcmp(reply + 4, "$SYS/broker/clients/connected2", 30) == 0);
	broker_stop(&b);
}

TEST(MqttBrokerClosesAClientThatSendsAPacketLargerThanItsBuffer)
{
	broker_t	b;
	int		fd = -1;
	static u8	big[2100];
	u32		n = 0;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "big", NULL, NULL, 0), 0);
	/* a PUBLISH of a 2000-byte payload: remaining length 2005 as a two-byte varint */
	big[n++] = MQTT_PUBLISH;
	n += mqtt_varint(2 + 3 + 2000, big + n);
	mqtt_string(big, &n, "a/b", 3);
	memset(big + n, 'x', 2000);
	n += 2000;
	ASSERT(ts_send_socket(fd, big, n));
	ASSERT(wait_closed(fd, WAIT_MS));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.publishes_in, 0);
}

TEST(MqttBrokerServesManyClientsAtOnce)
{
	broker_t	b;
	int		fds[MQTT_BROKER_SESSIONS];

	DEFER(broker_stop, &b);
	for (u32 i = 0; i < MQTT_BROKER_SESSIONS; i++)
		fds[i] = -1;
	ASSERT(broker_start(&b, NULL, NULL));
	for (u32 i = 0; i < MQTT_BROKER_SESSIONS; i++)
	{
		char	id[16];

		snprintf(id, sizeof(id), "c%u", i);
		fds[i] = connect_to(&b);
		ASSERT(fds[i] >= 0);
		ASSERT_MSG(connect_as(fds[i], id, NULL, NULL, 0) == 0, "client %u", i);
	}
	for (u32 i = 0; i < MQTT_BROKER_SESSIONS; i++)
		ASSERT_MSG(ping(fds[i]), "client %u", i);
	for (u32 i = 0; i < MQTT_BROKER_SESSIONS; i++)
		close(fds[i]);
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.connects, MQTT_BROKER_SESSIONS);
}

/* --- publishing: the test steps the broker itself, so it can change the devices without a lock --- */

typedef struct
{
	broker_t	b;
	arena_t*	arena;
	device_t*	devices[4];
	u32		device_count;
} world_t;

typedef struct
{
	int	fd;
	u8	buf[4096];
	u32	len;
} cli_t;

typedef struct
{
	char	topic[96];
	char	payload[64];
	bool	retain;
	u8	qos;
	u16	id;
} got_t;

static void
world_stop(void* arg)
{
	world_t*	w = arg;

	if (w->b.running)
		mqtt_broker_server_close(&w->b.server);
	w->b.running = false;
	arena_release(w->arena);
	w->arena = NULL;
}

static bool
world_start(world_t* w, u32 seed)
{
	mqtt_broker_server_options_t o = { .address = "127.0.0.1", .port = 0 };

	memset(w, 0, sizeof(*w));
	w->arena = ARENA_ALLOC();
	o.broker.devices      = w->devices;
	o.broker.device_count = &w->device_count;
	o.broker.seed         = seed;
	if (mqtt_broker_server_init(&w->b.server, &o) != ELK_OK)
		return false;
	w->b.port    = mqtt_broker_server_port(&w->b.server);
	w->b.running = true;
	return true;
}

static device_t*
add_device(world_t* w, const char* prefix)
{
	device_t*	d = device_new(w->arena, 0);

	snprintf(d->mqtt_prefix, sizeof(d->mqtt_prefix), "%s", prefix);
	d->start_ms = os_now_ms();		/* ramps and fault schedules count from here */
	w->devices[w->device_count++] = d;
	return d;
}

/* An unmapped point with an MQTT topic; returns its index. */
static u32
add_point(device_t* d, const char* topic, value_type_t type, f64 value)
{
	point_t	p = { .space = SPACE_NONE, .type = type, .kind = POINT_STATIC, .static_value = value,
		      .readable = true, .mqtt_topic = topic };

	if (type == VT_STRING)
	{
		p.length = 2;
		p.text   = "";
	}
	ASSERT_EQ(device_add_point(d, &p), NULL);
	return d->point_count - 1;
}

static void
set_value(device_t* d, u32 index, f64 value)
{
	val_t	v = { .type = VAL_NUM, .n = value };

	ASSERT(device_set_point_at(d, index, &v));
}

static void
clear_faults(device_t* d)
{
	memset(&d->faults, 0, sizeof(d->faults));
}

static void
pump(world_t* w, u32 ms)
{
	u64	end = os_now_ms() + ms;

	do
		mqtt_broker_server_step(&w->b.server, 5);
	while (os_now_ms() < end);
}

/* The first whole packet the client holds, taken out of its buffer. */
static bool
cli_take(cli_t* c, u8* pkt, u32* len)
{
	u8		first;
	const u8*	body;
	u32		body_len;
	u32		used;

	if (mqtt_packet_split(c->buf, c->len, &first, &body, &body_len, &used) != 1)
		return false;
	memcpy(pkt, c->buf, used);
	*len = used;
	memmove(c->buf, c->buf + used, c->len - used);
	c->len -= used;
	return true;
}

/* The next packet for the client, stepping the broker meanwhile; false after @p ms or on a close. */
static bool
cli_pkt(world_t* w, cli_t* c, u8* pkt, u32* len, u32 ms)
{
	u64	end = os_now_ms() + ms;

	for (;;)
	{
		ssize_t	got;

		if (cli_take(c, pkt, len))
			return true;
		if (os_now_ms() >= end)
			return false;
		mqtt_broker_server_step(&w->b.server, 5);
		got = recv_now(c->fd, c->buf + c->len, sizeof(c->buf) - c->len);
		if (got > 0)
			c->len += (u32)got;
		else if (got == 0)
			return false;
	}
}

static void
cli_close(void* arg)
{
	cli_t*	c = arg;

	if (c->fd >= 0)
		close(c->fd);
	c->fd = -1;
}

static void
cli_open(world_t* w, cli_t* c, const char* id)
{
	u8	frame[MQTT_CONNECT_MAX];
	u8	pkt[16];
	u32	len = mqtt_connect_frame(frame, sizeof(frame), id, NULL, NULL, 0, NULL, NULL, false);

	memset(c, 0, sizeof(*c));
	c->fd = ts_connect_loopback(w->b.port, AF_INET, WAIT_MS);
	ASSERT(c->fd >= 0);
	ASSERT(ts_send_socket(c->fd, frame, len));
	ASSERT(cli_pkt(w, c, pkt, &len, WAIT_MS));
	ASSERT_EQ(pkt[0], MQTT_CONNACK);
	ASSERT_EQ(pkt[3], 0);
}

static int
cli_subscribe(world_t* w, cli_t* c, const char* filter)
{
	u8	frame[300];
	u8	pkt[16];
	u32	len = mqtt_subscribe_frame(frame, sizeof(frame), 1, filter, false);

	ASSERT(ts_send_socket(c->fd, frame, len));
	ASSERT(cli_pkt(w, c, pkt, &len, WAIT_MS));
	ASSERT_EQ(pkt[0], MQTT_SUBACK);
	return pkt[4];
}

static void
cli_unsubscribe(world_t* w, cli_t* c, const char* filter)
{
	u8	frame[300];
	u8	pkt[16];
	u32	len = mqtt_subscribe_frame(frame, sizeof(frame), 2, filter, true);

	ASSERT(ts_send_socket(c->fd, frame, len));
	ASSERT(cli_pkt(w, c, pkt, &len, WAIT_MS));
	ASSERT_EQ(pkt[0], MQTT_UNSUBACK);
}

/* The next PUBLISH the client gets within @p ms; false when none comes. */
static bool
cli_publish(world_t* w, cli_t* c, got_t* got, u32 ms)
{
	u8	pkt[MQTT_BROKER_FRAME_MAX];
	u32	len;

	if (!cli_pkt(w, c, pkt, &len, ms))
		return false;
	{
		mqtt_publish_t	p;
		const u8*	body = NULL;
		u32		body_len = 0;
		u32		used = 0;
		u8		first = 0;

		ASSERT_EQ(pkt[0] & 0xF0, MQTT_PUBLISH);
		ASSERT_EQ(mqtt_packet_split(pkt, len, &first, &body, &body_len, &used), 1);
		ASSERT(mqtt_parse_publish(first, body, body_len, &p));
		ASSERT(p.topic_len < sizeof(got->topic) && p.payload_len < sizeof(got->payload));
		memcpy(got->topic, p.topic, p.topic_len);
		got->topic[p.topic_len] = '\0';
		memcpy(got->payload, p.payload, p.payload_len);
		got->payload[p.payload_len] = '\0';
		got->retain = p.retain;
		got->qos    = p.qos;
		got->id     = p.packet_id;
	}
	return true;
}

/* Every PUBLISH of the next @p ms; returns how many (at most @p cap). */
static u32
cli_collect(world_t* w, cli_t* c, got_t* out, u32 cap, u32 ms)
{
	u64	end = os_now_ms() + ms;
	u32	n = 0;

	while (n < cap &&
	       os_now_ms() < end)
	{
		if (cli_publish(w, c, &out[n], 20))
			n++;
	}
	return n;
}

static bool
has(const got_t* list, u32 n, const char* topic, const char* payload, bool retain)
{
	for (u32 i = 0; i < n; i++)
	{
		if (strcmp(list[i].topic, topic) == 0 &&
		    strcmp(list[i].payload, payload) == 0 &&
		    list[i].retain == retain)
			return true;
	}
	return false;
}

TEST(MqttBrokerSendsTheCurrentValuesOnSubscribeThenEveryChange)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* boiler;
	got_t	got[16];
	u32	n;
	u32	temperature;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	boiler = add_device(&w, "/boiler");
	temperature = add_point(boiler, "/temperature", VT_F32, 21.5);
	add_point(boiler, "/setpoint", VT_U16, 7);
	add_point(boiler, "/ready", VT_BOOL, 1);
	add_point(boiler, "/name", VT_STRING, 0);
	{	/* a point without a topic, and one that clients may not read, are never sent */
		point_t	p = { .space = SPACE_NONE, .type = VT_U16, .kind = POINT_STATIC, .readable = true };
		point_t	hidden = { .space = SPACE_NONE, .type = VT_U16, .kind = POINT_STATIC, .readable = false,
				   .mqtt_topic = "/hidden" };

		ASSERT_EQ(device_add_point(boiler, &p), NULL);
		ASSERT_EQ(device_add_point(boiler, &hidden), NULL);
	}
	cli_open(&w, &c, "sub");
	ASSERT_EQ(cli_subscribe(&w, &c, "boiler/#"), 0);
	n = cli_collect(&w, &c, got, 16, 400);
	ASSERT_EQ(n, 3 + 1);			/* temperature, setpoint, ready and the empty name */
	ASSERT(has(got, n, "boiler/temperature", "21.5", true));
	ASSERT(has(got, n, "boiler/setpoint", "7", true));
	ASSERT(has(got, n, "boiler/ready", "true", true));
	ASSERT(has(got, n, "boiler/name", "", true));
	/* nothing more while nothing changes, then one live publish per change, without the retain flag */
	ASSERT_EQ(cli_collect(&w, &c, got, 16, 300), 0);
	set_value(boiler, temperature, 22);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].topic, "boiler/temperature");
	ASSERT_EQ(got[0].payload, "22");
	ASSERT_EQ(got[0].retain, false);
	ASSERT_EQ(cli_collect(&w, &c, got, 16, 300), 0);
}

TEST(MqttBrokerMatchesEveryFilterForm)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* boiler;
	device_t* pump_device;
	device_t* hidden_device;
	got_t	got[16];
	static const struct { const char* filter; u32 count; const char* topic; } cases[] = {
		{ "boiler/temperature", 1, "boiler/temperature" },
		{ "boiler/+", 2, "boiler/setpoint" },
		{ "+/setpoint", 2, "pump/setpoint" },
		{ "pump/#", 2, "pump/flow" },
		{ "+/+", 4, "pump/setpoint" },
		{ "#", 4, "boiler/temperature" },
		{ "boiler/#", 2, "boiler/temperature" },
		{ "nobody/#", 0, NULL },
		{ "boiler/temperature/x", 0, NULL },
	};

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	boiler = add_device(&w, "/boiler");
	pump_device = add_device(&w, "pump");
	hidden_device = add_device(&w, "/$private");
	add_point(boiler, "/temperature", VT_F32, 21.5);
	add_point(boiler, "/setpoint", VT_U16, 7);
	add_point(pump_device, "/setpoint", VT_U16, 3);
	add_point(pump_device, "flow", VT_U16, 9);
	add_point(hidden_device, "/secret", VT_U16, 1);
	cli_open(&w, &c, "sub");
	for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		u32	n;

		ASSERT_MSG(cli_subscribe(&w, &c, cases[i].filter) == 0, "%s", cases[i].filter);
		n = cli_collect(&w, &c, got, 16, 250);
		ASSERT_MSG(n == cases[i].count, "%s: %u publishes", cases[i].filter, n);
		if (cases[i].topic)
		{
			bool	found = false;

			for (u32 k = 0; k < n; k++)
				found = found || strcmp(got[k].topic, cases[i].topic) == 0;
			ASSERT_MSG(found, "%s misses %s", cases[i].filter, cases[i].topic);
		}
		cli_unsubscribe(&w, &c, cases[i].filter);
	}
	/* `#` does not match a `$` topic, an explicit `$private/#` does */
	ASSERT_EQ(cli_subscribe(&w, &c, "#"), 0);
	{
		u32	n = cli_collect(&w, &c, got, 16, 250);

		for (u32 k = 0; k < n; k++)
			ASSERT(got[k].topic[0] != '$');
	}
	ASSERT_EQ(cli_subscribe(&w, &c, "$private/#"), 0);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].topic, "$private/secret");
}

TEST(MqttBrokerStopsSendingAfterUnsubscribe)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	got_t	got[8];
	u32	level;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/tank");
	level = add_point(d, "/level", VT_U16, 1);
	cli_open(&w, &c, "sub");
	ASSERT_EQ(cli_subscribe(&w, &c, "tank/level"), 0);
	ASSERT_EQ(cli_collect(&w, &c, got, 8, 200), 1);
	cli_unsubscribe(&w, &c, "tank/level");
	set_value(d, level, 2);
	ASSERT_EQ(cli_collect(&w, &c, got, 8, 400), 0);
	/* subscribing again owes the current value once more */
	ASSERT_EQ(cli_subscribe(&w, &c, "tank/level"), 0);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].payload, "2");
	ASSERT_EQ(got[0].retain, true);
}

TEST(MqttBrokerPublishesPointsAndDevicesAddedLater)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* first;
	device_t* second;
	got_t	got[16];
	u32	n;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	first = add_device(&w, "/a");
	add_point(first, "/x", VT_U16, 1);
	cli_open(&w, &c, "sub");
	ASSERT_EQ(cli_subscribe(&w, &c, "#"), 0);
	ASSERT_EQ(cli_collect(&w, &c, got, 16, 200), 1);
	add_point(first, "/y", VT_U16, 2);		/* a point added after the subscription */
	n = cli_collect(&w, &c, got, 16, 600);
	ASSERT(has(got, n, "a/y", "2", false));
	second = add_device(&w, "/b");			/* and a device */
	add_point(second, "/z", VT_U16, 3);
	n = cli_collect(&w, &c, got, 16, 600);
	ASSERT(has(got, n, "b/z", "3", false));
	/* a new subscription sees all three */
	ASSERT_EQ(cli_subscribe(&w, &c, "+/+"), 0);
	n = cli_collect(&w, &c, got, 16, 300);
	ASSERT(has(got, n, "a/x", "1", true));
	ASSERT(has(got, n, "a/y", "2", true));
	ASSERT(has(got, n, "b/z", "3", true));
}

TEST(MqttBrokerAppliesTheDeviceFaultsToEveryPublish)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	got_t	got[8];
	u32	level;
	u64	start;
	static const fault_kind_t suppressing[] = { FAULT_ERROR, FAULT_DROP, FAULT_SENSOR_DISCONNECT };

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/tank");
	level = add_point(d, "/level", VT_U16, 5);
	cli_open(&w, &c, "sub");

	for (u32 i = 0; i < sizeof(suppressing) / sizeof(suppressing[0]); i++)
	{
		ts_set_fault(d, suppressing[i], 0, 0, 100);
		ASSERT_EQ(cli_subscribe(&w, &c, "tank/level"), 0);	/* the retained value is suppressed too */
		ASSERT_MSG(cli_collect(&w, &c, got, 8, 250) == 0, "fault %u", i);
		set_value(d, level, 10 + i);
		ASSERT_MSG(cli_collect(&w, &c, got, 8, 250) == 0, "fault %u", i);
		clear_faults(d);
	}
	/* once the fault is gone the next change goes through */
	set_value(d, level, 99);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].payload, "99");

	/* corrupt flips the last byte of the frame, which is the last byte of the payload */
	ts_set_fault(d, FAULT_CORRUPT, 0, 0, 100);
	set_value(d, level, 55);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].payload[0], '5');
	ASSERT_EQ((u8)got[0].payload[1], (u8)('5' ^ 0xFF));
	clear_faults(d);

	/* delay holds the publish for its time */
	ts_set_fault(d, FAULT_DELAY, 400, 0, 100);
	set_value(d, level, 66);
	start = os_now_ms();
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].payload, "66");
	ASSERT(os_now_ms() - start >= 380);
	clear_faults(d);
	ASSERT(w.b.server.adapter.delayed >= 1);
	ASSERT(w.b.server.adapter.dropped_fault >= 6);
}

TEST(MqttBrokerSendsAPublishThenRestartsTheDeviceOnARestartFault)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	got_t	got[8];
	u32	level;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/tank");
	level = add_point(d, "/level", VT_U16, 5);
	cli_open(&w, &c, "sub");
	ASSERT_EQ(cli_subscribe(&w, &c, "tank/level"), 0);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].payload, "5");
	ts_set_fault(d, FAULT_RESTART, 0, 0, 100);
	set_value(d, level, 50);
	ASSERT(cli_publish(&w, &c, &got[0], WAIT_MS));
	ASSERT_EQ(got[0].payload, "50");		/* sent, then the device went back to its start values */
	ASSERT(cli_publish(&w, &c, &got[1], WAIT_MS));
	ASSERT_EQ(got[1].payload, "5");
}

TEST(MqttBrokerConflatesAFastPointForAClientThatReadsSlowly)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	got_t	got[64];
	u32	n;
	point_t	ramp = { .space = SPACE_NONE, .type = VT_U32, .kind = POINT_RAMP, .readable = true, .mqtt_topic = "/count",
			 .ramp = { .from = 0, .to = 100000, .step = 1, .every_ms = 5, .mode = RAMP_HOLD } };

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/m");
	ASSERT_EQ(device_add_point(d, &ramp), NULL);
	ts_set_fault(d, FAULT_DELAY, 300, 0, 100);			/* each publish waits 300 ms: the client is slow */
	cli_open(&w, &c, "sub");
	ASSERT_EQ(cli_subscribe(&w, &c, "m/count"), 0);
	n = cli_collect(&w, &c, got, 64, 1700);
	/* 1.7 s of a point that changes every 5 ms: a few publishes, not hundreds, rising, and the last is recent */
	ASSERT_MSG(n >= 3 && n <= 9, "%u publishes", n);
	for (u32 i = 1; i < n; i++)
		ASSERT(strtoul(got[i].payload, NULL, 10) > strtoul(got[i - 1].payload, NULL, 10) + 20);
}

TEST(MqttBrokerKeepsServingOthersWhileOneClientDoesNotRead)
{
	world_t	w;
	cli_t	stuck = { .fd = -1 };
	cli_t	other = { .fd = -1 };
	device_t* d;
	device_t* quiet;
	got_t	got;
	u32	flag;
	u64	end;
	bool	blocked = false;
	static const u8	req[] = { MQTT_PINGREQ, 0 };
	u8	pkt[MQTT_BROKER_FRAME_MAX];
	u32	len;
	bool	pong = false;

	DEFER(world_stop, &w);
	DEFER(cli_close, &stuck);
	DEFER(cli_close, &other);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/load");
	for (u32 i = 0; i < 400; i++)
	{
		char		name[240];
		static char	names[400][240];
		point_t		ramp = { .space = SPACE_NONE, .type = VT_U32, .kind = POINT_RAMP, .readable = true,
					 .ramp = { .from = 0, .to = 1000000000, .step = 1, .every_ms = 1, .mode = RAMP_HOLD } };

		size_t		head = (size_t)snprintf(name, sizeof(name), "/p%u-", i);

		memset(name + head, 'x', 200);		/* long topics: a few thousand publishes fill the buffers */
		name[head + 200] = '\0';
		memcpy(names[i], name, sizeof(name));
		ramp.mqtt_topic = names[i];
		ASSERT_EQ(device_add_point(d, &ramp), NULL);
	}
	quiet = add_device(&w, "/quiet");
	flag = add_point(quiet, "/flag", VT_U16, 0);
	/* a client with a small receive window that subscribes to all 400 fast points and then never reads */
	{
		int	small = 4096;

		memset(&stuck, 0, sizeof(stuck));
		stuck.fd = (int)socket(AF_INET, SOCK_STREAM, 0);
		setsockopt(stuck.fd, SOL_SOCKET, SO_RCVBUF, &small, sizeof(small));
		{
			struct sockaddr_in a = { .sin_family = AF_INET, .sin_port = htons(w.b.port) };
			u8		frame[MQTT_CONNECT_MAX];

			inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
			ASSERT_EQ(connect(stuck.fd, (struct sockaddr*)&a, sizeof(a)), 0);
			len = mqtt_connect_frame(frame, sizeof(frame), "stuck", NULL, NULL, 0, NULL, NULL, false);
			ASSERT(ts_send_socket(stuck.fd, frame, len));
			ASSERT(cli_pkt(&w, &stuck, pkt, &len, WAIT_MS));
			len = mqtt_subscribe_frame(frame, sizeof(frame), 1, "load/#", false);
			ASSERT(ts_send_socket(stuck.fd, frame, len));
			pump(&w, 20);
		}
	}
	cli_open(&w, &other, "other");
	ASSERT_EQ(cli_subscribe(&w, &other, "quiet/flag"), 0);
	ASSERT(cli_publish(&w, &other, &got, WAIT_MS));	/* the retained value */
	/* the stuck client is not reading: wait until the broker cannot write to it any more, which shows as
	 * a publish waiting in its queue while nothing new is built for 300 ms */
	end = os_now_ms() + 15000;
	while (os_now_ms() < end &&
	       !blocked)
	{
		u64	before = w.b.server.adapter.publishes_out;

		pump(&w, 300);
		for (u32 i = 0; i < MQTT_BROKER_SESSIONS; i++)
			blocked = blocked || (w.b.server.adapter.sessions[i].up &&
					      strcmp(w.b.server.adapter.sessions[i].client_id, "stuck") == 0 &&
					      w.b.server.adapter.sessions[i].tx_len > 0 &&
					      w.b.server.adapter.publishes_out == before);
	}
	ASSERT_MSG(blocked, "the stuck client was never backed up: %llu publishes out, %u points",
		   (unsigned long long)w.b.server.adapter.publishes_out, w.b.server.adapter.point_count);
	/* the other client is served at once, and so is a PINGREQ of the stuck one once it reads again */
	set_value(quiet, flag, 1);
	ASSERT(cli_publish(&w, &other, &got, 1000));
	ASSERT_EQ(got.payload, "1");
	ASSERT(ts_send_socket(stuck.fd, req, sizeof(req)));
	end = os_now_ms() + 15000;
	while (os_now_ms() < end &&
	       !pong)
	{
		while (cli_take(&stuck, pkt, &len))
			pong = pong || pkt[0] == MQTT_PINGRESP;
		{
			ssize_t	r = recv_now(stuck.fd, stuck.buf + stuck.len, sizeof(stuck.buf) - stuck.len);

			if (r > 0)
				stuck.len += (u32)r;
		}
		mqtt_broker_server_step(&w.b.server, 0);
	}
	ASSERT(pong);
}

/* --- writes from clients --- */

/* A point with a topic and a Modbus mapping; returns its index. */
static u32
add_mapped(device_t* d, const char* topic, space_kind_t space, u32 address, value_type_t type, f64 value)
{
	point_t	p = { .space = space, .address = address, .type = type, .kind = POINT_STATIC, .static_value = value,
		      .readable = true, .mqtt_topic = topic };

	if (type == VT_STRING)
	{
		p.length = 3;
		p.text   = "";
	}
	ASSERT_EQ(device_add_point(d, &p), NULL);
	return d->point_count - 1;
}

/* Sends a PUBLISH of @p qos (with @p id for 1 and 2). */
static void
cli_send_publish(cli_t* c, u8 qos, u16 id, const char* topic, const char* payload)
{
	u8	frame[MQTT_BROKER_FRAME_MAX];
	u32	len = 1;
	u32	rest = 2 + (u32)strlen(topic) + (qos ? 2u : 0u) + (u32)strlen(payload);

	frame[0] = (u8)(MQTT_PUBLISH | (qos << 1));
	len += mqtt_varint(rest, frame + len);
	mqtt_string(frame, &len, topic, (u32)strlen(topic));
	if (qos)
	{
		frame[len++] = (u8)(id >> 8);
		frame[len++] = (u8)id;
	}
	memcpy(frame + len, payload, strlen(payload));
	ASSERT(ts_send_socket(c->fd, frame, len + (u32)strlen(payload)));
}

/* The acknowledgement of a publish within @p ms: its type and id, false when none comes. */
static bool
cli_ack(world_t* w, cli_t* c, u8* type, u16* id, u32 ms)
{
	u8	pkt[16];
	u32	len;

	if (!cli_pkt(w, c, pkt, &len, ms))
		return false;
	*type = pkt[0];
	*id   = (u16)((pkt[2] << 8) | pkt[3]);
	return len == 4;
}

static bool
cli_ping(world_t* w, cli_t* c)
{
	static const u8	req[] = { MQTT_PINGREQ, 0 };
	u8		pkt[16];
	u32		len;

	return ts_send_socket(c->fd, req, sizeof(req)) &&
	       cli_pkt(w, c, pkt, &len, WAIT_MS) &&
	       pkt[0] == MQTT_PINGRESP;
}

static f64
value_of(device_t* d, u32 index)
{
	val_t	v = { 0 };

	ASSERT(device_get_point_at(d, index, &v));
	return v.type == VAL_BOOL ? (v.b ? 1.0 : 0.0) : v.n;
}

TEST(MqttBrokerWritesEveryTypeAsAModbusWriteWould)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	static const struct { const char* topic; value_type_t type; space_kind_t space; u32 address; const char* payload; f64 want; } cases[] = {
		{ "/u16", VT_U16, SPACE_HOLDING, 0, "65535", 65535 },
		{ "/s16", VT_S16, SPACE_HOLDING, 1, "-32768", -32768 },
		{ "/u32", VT_U32, SPACE_HOLDING, 2, "4000000000", 4000000000.0 },
		{ "/s32", VT_S32, SPACE_HOLDING, 4, "-2000000000", -2000000000.0 },
		{ "/f32", VT_F32, SPACE_HOLDING, 6, "21.5", 21.5 },
		{ "/f64", VT_F64, SPACE_HOLDING, 8, "-0.125", -0.125 },
		{ "/u64", VT_U64, SPACE_HOLDING, 12, "123456789", 123456789.0 },
		{ "/s64", VT_S64, SPACE_HOLDING, 16, "-5", -5 },
		{ "/bool", VT_BOOL, SPACE_COIL, 0, "true", 1 },
		{ "/one", VT_BOOL, SPACE_COIL, 1, "1", 1 },
		{ "/free", VT_U16, SPACE_NONE, 0, "42", 42 },
	};
	u32	index[sizeof(cases) / sizeof(cases[0])];
	u32	text;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/plant");
	for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		index[i] = add_mapped(d, cases[i].topic, cases[i].space, cases[i].address, cases[i].type, 0);
	text = add_mapped(d, "/text", SPACE_HOLDING, 30, VT_STRING, 0);
	cli_open(&w, &c, "writer");
	for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
		cli_send_publish(&c, 0, 0, cases[i].topic[0] == '/' ? (const char*[]){ "plant/u16", "plant/s16", "plant/u32", "plant/s32", "plant/f32",
			"plant/f64", "plant/u64", "plant/s64", "plant/bool", "plant/one", "plant/free" }[i] : "", cases[i].payload);
	cli_send_publish(&c, 0, 0, "plant/text", "hey");
	pump(&w, 100);
	for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		u16	want[4] = { 0 };
		u16	got[4] = { 0 };
		u32	width = cases[i].type == VT_BOOL ? 1 : cases[i].type == VT_U16 || cases[i].type == VT_S16 ? 1 :
				cases[i].type == VT_U32 || cases[i].type == VT_S32 || cases[i].type == VT_F32 ? 2 : 4;

		ASSERT_MSG(value_of(d, index[i]) == cases[i].want, "%s", cases[i].topic);
		ASSERT_EQ(d->points[index[i]].kind, POINT_STATIC);
		/* what a Modbus write of the same value stores */
		if (cases[i].type == VT_BOOL)
			want[0] = 1;
		else
			encode_value(cases[i].type, d->points[index[i]].order, d->points[index[i]].byte_order, cases[i].want, want);
		if (cases[i].space == SPACE_NONE)
			memcpy(got, d->points[index[i]].words, width * sizeof(u16));
		else
			ASSERT(device_read(d, cases[i].space, cases[i].address, width, got));
		ASSERT_MSG(memcmp(want, got, width * sizeof(u16)) == 0, "%s registers", cases[i].topic);
	}
	{
		char	out[16];

		ASSERT(device_get_string(d, SPACE_HOLDING, 30, out, sizeof(out)));
		ASSERT_EQ(out, "hey");
		(void)text;
	}
	ASSERT(cli_ping(&w, &c));
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_OK], 12);
}

TEST(MqttBrokerRefusesWhatAModbusWriteWouldAndStillAcknowledges)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	u32	locked;
	u32	discrete;
	u32	machine;
	u32	ranged;
	u32	plain;
	u8	type;
	u16	id;
	static const struct { const char* topic; const char* payload; } sent[] = {
		{ "d/locked", "9" }, { "d/discrete", "true" }, { "d/machine", "9" }, { "d/ranged", "5" },
		{ "d/ranged", "21" }, { "d/plain", "abc" }, { "d/plain", "70000" }, { "d/plain", "-1" },
		{ "d/plain", "" }, { "d/nobody", "9" }, { "d/plain/extra", "9" },
	};

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/d");
	locked = add_mapped(d, "/locked", SPACE_HOLDING, 0, VT_U16, 1);
	d->points[locked].read_only = true;
	discrete = add_mapped(d, "/discrete", SPACE_DISCRETE, 0, VT_BOOL, 0);
	machine = add_mapped(d, "/machine", SPACE_HOLDING, 1, VT_U16, 2);
	d->points[machine].kind = POINT_MACHINE;
	ranged = add_mapped(d, "/ranged", SPACE_HOLDING, 2, VT_U16, 15);
	d->points[ranged].has_range = true;
	d->points[ranged].range_min = 10;
	d->points[ranged].range_max = 20;
	plain = add_mapped(d, "/plain", SPACE_HOLDING, 3, VT_U16, 3);
	cli_open(&w, &c, "writer");
	for (u32 i = 0; i < sizeof(sent) / sizeof(sent[0]); i++)
	{
		cli_send_publish(&c, 1, (u16)(i + 1), sent[i].topic, sent[i].payload);
		ASSERT_MSG(cli_ack(&w, &c, &type, &id, WAIT_MS), "publish %u", i);
		ASSERT_EQ(type, MQTT_PUBACK);		/* MQTT 3.1.1 has no negative acknowledgement */
		ASSERT_EQ(id, i + 1);
	}
	ASSERT_EQ(value_of(d, locked), 1);
	ASSERT_EQ(value_of(d, machine), 2);
	ASSERT_EQ(value_of(d, ranged), 15);
	ASSERT_EQ(value_of(d, plain), 3);
	ASSERT_EQ(value_of(d, discrete), 0);
	ASSERT(cli_ping(&w, &c));			/* the connection stays up */
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_NOT_WRITABLE], 2);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_MACHINE], 1);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_OUT_OF_RANGE], 2);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_BAD_PAYLOAD], 4);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_UNKNOWN_TOPIC], 2);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_OK], 0);
}

TEST(MqttBrokerShowsAWriteToItsWriterAndToOtherSubscribers)
{
	world_t	w;
	cli_t	writer = { .fd = -1 };
	cli_t	reader = { .fd = -1 };
	device_t* d;
	got_t	got;

	DEFER(world_stop, &w);
	DEFER(cli_close, &writer);
	DEFER(cli_close, &reader);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/d");
	add_point(d, "/level", VT_U16, 3);
	cli_open(&w, &writer, "writer");
	cli_open(&w, &reader, "reader");
	ASSERT_EQ(cli_subscribe(&w, &writer, "d/level"), 0);
	ASSERT_EQ(cli_subscribe(&w, &reader, "d/#"), 0);
	ASSERT(cli_publish(&w, &writer, &got, WAIT_MS));
	ASSERT_EQ(got.payload, "3");
	ASSERT(cli_publish(&w, &reader, &got, WAIT_MS));
	ASSERT_EQ(got.payload, "3");
	cli_send_publish(&writer, 0, 0, "d/level", "8");
	ASSERT(cli_publish(&w, &writer, &got, WAIT_MS));	/* its own write, back through the watch */
	ASSERT_EQ(got.payload, "8");
	ASSERT_EQ(got.retain, false);
	ASSERT(cli_publish(&w, &reader, &got, WAIT_MS));
	ASSERT_EQ(got.payload, "8");
	/* the retain flag of an inbound publish does nothing: the point is the state */
	{
		u8	frame[64];
		u32	len = mqtt_publish_frame(frame, sizeof(frame), "d/level", (const u8*)"9", 1, true);

		ASSERT(ts_send_socket(writer.fd, frame, len));
	}
	ASSERT(cli_publish(&w, &reader, &got, WAIT_MS));
	ASSERT_EQ(got.payload, "9");
	ASSERT_EQ(got.retain, false);
}

TEST(MqttBrokerAppliesTheDeviceFaultsToTheAcknowledgementOfAWrite)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	u32	level;
	u8	type;
	u16	id;
	u64	start;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/d");
	level = add_mapped(d, "/level", SPACE_HOLDING, 0, VT_U16, 3);
	cli_open(&w, &c, "writer");

	/* delay: applied at once, acknowledged later */
	ts_set_fault(d, FAULT_DELAY, 400, 0, 100);
	start = os_now_ms();
	cli_send_publish(&c, 1, 1, "d/level", "10");
	pump(&w, 100);
	ASSERT_EQ(value_of(d, level), 10);
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(type, MQTT_PUBACK);
	ASSERT(os_now_ms() - start >= 380);
	clear_faults(d);

	/* error and drop: applied, never acknowledged; the next ping is the next packet */
	{
		static const fault_kind_t kinds[] = { FAULT_ERROR, FAULT_DROP };

		for (u32 i = 0; i < 2; i++)
		{
			ts_set_fault(d, kinds[i], 0, 0, 100);
			cli_send_publish(&c, 1, (u16)(2 + i), "d/level", i ? "12" : "11");
			ASSERT_MSG(!cli_ack(&w, &c, &type, &id, 250), "fault %u", i);
			ASSERT_EQ(value_of(d, level), i ? 12 : 11);
			clear_faults(d);
		}
	}
	ASSERT(cli_ping(&w, &c));
	ASSERT_EQ(w.b.server.adapter.acks_dropped, 2);

	/* corrupt flips the last byte of the acknowledgement */
	ts_set_fault(d, FAULT_CORRUPT, 0, 0, 100);
	cli_send_publish(&c, 1, 5, "d/level", "13");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(type, MQTT_PUBACK);
	ASSERT_EQ(id, (u16)(5 ^ 0xFF));
	clear_faults(d);

	/* restart: the acknowledgement is built, then the device goes back to its start values */
	ts_set_fault(d, FAULT_RESTART, 0, 0, 100);
	cli_send_publish(&c, 1, 6, "d/level", "14");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(id, 6);
	pump(&w, 50);
	ASSERT_EQ(value_of(d, level), 3);
}

static struct
{
	u32	accesses;
	u32	written;
	u32	point_calls;
	u32	veto_value;
	int	protocol;
	u8	function_code;
	space_kind_t space;
	u32	address;
	u32	count;
	u16	first_word;
} g_hooks;

static u8
test_access_hook(void* user, device_t* dev, const device_access_t* access)
{
	(void)dev;
	g_hooks.accesses++;
	g_hooks.protocol      = access->protocol;
	g_hooks.function_code = access->function_code;
	g_hooks.space         = access->space;
	g_hooks.address       = access->address;
	g_hooks.count         = access->count;
	g_hooks.first_word    = access->values ? access->values[0] : 0xFFFF;
	return access->write && access->values && access->values[0] == (u16)*(const u32*)user ? 3 : 0;
}

static void
test_written_hook(void* user, device_t* dev, const device_access_t* access)
{
	(void)user;
	(void)dev;
	(void)access;
	g_hooks.written++;
}

static void
test_point_hook(void* user, device_t* dev, const device_access_t* access)
{
	(void)user;
	(void)dev;
	g_hooks.point_calls++;
	g_hooks.protocol = access->protocol;
}

TEST(MqttBrokerRunsTheDeviceHooksAndPointCallbacksOfAWrite)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	u32	mapped;
	u32	free_point;
	u8	type;
	u16	id;
	point_t	p = { .space = SPACE_HOLDING, .address = 4, .type = VT_U16, .kind = POINT_STATIC, .static_value = 1,
		      .readable = true, .mqtt_topic = "/watched", .on_write = test_point_hook };

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	memset(&g_hooks, 0, sizeof(g_hooks));
	g_hooks.veto_value = 66;
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/d");
	ASSERT_EQ(device_add_point(d, &p), NULL);
	mapped = d->point_count - 1;
	d->point_hooks++;
	free_point = add_point(d, "/free", VT_U16, 2);
	d->access_fn    = test_access_hook;
	d->access_user  = &g_hooks.veto_value;
	d->written_fn   = test_written_hook;
	cli_open(&w, &c, "writer");

	cli_send_publish(&c, 1, 1, "d/watched", "7");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(value_of(d, mapped), 7);
	ASSERT_EQ(g_hooks.accesses, 1);
	ASSERT_EQ(g_hooks.written, 1);
	ASSERT_EQ(g_hooks.point_calls, 1);		/* the on-write callback of a mapped point runs */
	ASSERT_EQ(g_hooks.protocol, ACCESS_MQTT);
	ASSERT_EQ(g_hooks.function_code, 0);
	ASSERT_EQ(g_hooks.space, SPACE_HOLDING);
	ASSERT_EQ(g_hooks.address, 4);
	ASSERT_EQ(g_hooks.count, 1);
	ASSERT_EQ(g_hooks.first_word, 7);

	cli_send_publish(&c, 1, 2, "d/free", "5");	/* a point without a Modbus mapping reaches the hooks as well */
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(value_of(d, free_point), 5);
	ASSERT_EQ(g_hooks.accesses, 2);
	ASSERT_EQ(g_hooks.written, 2);
	ASSERT_EQ(g_hooks.point_calls, 1);
	ASSERT_EQ(g_hooks.space, SPACE_NONE);
	ASSERT_EQ(g_hooks.address, 0);

	/* the access hook may veto: nothing is written, the publish is acknowledged all the same */
	cli_send_publish(&c, 1, 3, "d/watched", "66");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(value_of(d, mapped), 7);
	ASSERT_EQ(g_hooks.written, 2);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_VETOED], 1);
	ASSERT_EQ(w.b.server.adapter.writes[MQTT_WRITE_OK], 2);
}

TEST(MqttBrokerTakesQos2WritesOnceAndBoundsTheOnesInFlight)
{
	world_t	w;
	cli_t	c = { .fd = -1 };
	device_t* d;
	u32	counter;
	u8	type;
	u16	id;
	static const u8	pubrel[] = { MQTT_PUBREL, 2, 0, 1 };

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 0));
	d = add_device(&w, "/d");
	counter = add_mapped(d, "/n", SPACE_HOLDING, 0, VT_U16, 0);
	cli_open(&w, &c, "writer");
	cli_send_publish(&c, 2, 1, "d/n", "5");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(type, MQTT_PUBREC);
	ASSERT_EQ(value_of(d, counter), 5);
	{	/* the host changes it (and leaves it a static point); a repeat of the publish must not write 5 again */
		val_t	six = { .type = VAL_NUM, .n = 6 };

		ASSERT(device_set_point_host(d, SPACE_HOLDING, 0, &six));
	}
	cli_send_publish(&c, 2, 1, "d/n", "5");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(type, MQTT_PUBREC);
	ASSERT_EQ(value_of(d, counter), 6);
	ASSERT(ts_send_socket(c.fd, pubrel, sizeof(pubrel)));
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(type, MQTT_PUBCOMP);
	/* with the id released it is a new publish again */
	cli_send_publish(&c, 2, 1, "d/n", "7");
	ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	ASSERT_EQ(value_of(d, counter), 7);
	/* eight ids may wait for their PUBREL (id 1 is one of them); a ninth closes the connection */
	for (u16 n = 2; n <= MQTT_BROKER_QOS2; n++)
	{
		cli_send_publish(&c, 2, n, "d/n", "1");
		ASSERT(cli_ack(&w, &c, &type, &id, WAIT_MS));
	}
	cli_send_publish(&c, 2, 100, "d/n", "1");
	ASSERT(!cli_ack(&w, &c, &type, &id, 500));
}

#if WITH_TLS
#define TLS_CA_PATH		"tests/tls/ca.pem"
#define TLS_SERVER_CERT_PATH	"tests/tls/server.pem"
#define TLS_SERVER_KEY_PATH	"tests/tls/server.key"

static void
tls_close(void* arg)
{
	tls_client_close(arg);
}

TEST(MqttBrokerSpeaksOverTls)
{
	broker_t		b;
	tls_client_t		client = { .fd = -1, .ssl = NULL };
	mqtt_broker_server_options_t o = { .address = "127.0.0.1", .port = 0, .tls_enabled = true,
					   .tls_handshake_timeout_ms = 2000 };
	u8			frame[MQTT_CONNECT_MAX];
	u8			reply[8];
	static const u8		req[] = { MQTT_PINGREQ, 0 };
	u32			len = mqtt_connect_frame(frame, sizeof(frame), "tls-client", NULL, NULL, 30, NULL, NULL, false);

	o.tls.certificate = TLS_SERVER_CERT_PATH;
	o.tls.private_key = TLS_SERVER_KEY_PATH;
	DEFER(broker_stop, &b);
	DEFER(tls_close, &client);
	ASSERT(broker_start_with(&b, &o));
	ASSERT_MSG(tls_client_open(b.port, NULL, NULL, TLS_CA_PATH, &client), "TLS client: %s", tls_client_error());
	ASSERT(tls_client_write_all(&client, frame, len));
	ASSERT(tls_client_read_exact(&client, reply, 4));
	ASSERT_EQ(reply[0], MQTT_CONNACK);
	ASSERT_EQ(reply[3], 0);
	ASSERT(tls_client_write_all(&client, req, sizeof(req)));
	ASSERT(tls_client_read_exact(&client, reply, 2));
	ASSERT_EQ(reply[0], MQTT_PINGRESP);
}
#endif

/* --- QoS 1 and 2 towards a subscriber --- */

static int
cli_subscribe_qos(world_t* w, cli_t* c, const char* filter, u8 qos)
{
	u8	frame[300];
	u8	pkt[16];
	u32	len = mqtt_subscribe_frame(frame, sizeof(frame), 1, filter, false);

	frame[len - 1] = qos;
	ASSERT(ts_send_socket(c->fd, frame, len));
	ASSERT(cli_pkt(w, c, pkt, &len, WAIT_MS));
	ASSERT_EQ(pkt[0], MQTT_SUBACK);
	return pkt[4];
}

static void
cli_send_ack(cli_t* c, u8 type, u16 id)
{
	u8	frame[4];

	ASSERT(ts_send_socket(c->fd, frame, mqtt_puback_frame(frame, sizeof(frame), type, id)));
}

TEST(MqttBrokerSendsAtTheSubscribedQosAndKeepsAWindow)
{
	enum { POINTS = MQTT_BROKER_INFLIGHT + 4 };
	world_t		w;
	cli_t		c = { .fd = -1 };
	static char	topics[POINTS][8];
	got_t		got[POINTS + 1];
	u32		n;

	DEFER(world_stop, &w);
	DEFER(cli_close, &c);
	ASSERT(world_start(&w, 1));
	{
		device_t*	d = add_device(&w, "d");

		for (u32 i = 0; i < POINTS; i++)
		{
			snprintf(topics[i], sizeof(topics[i]), "p%u", i);
			(void)add_point(d, topics[i], VT_U16, i);
		}
	}
	cli_open(&w, &c, "sub");
	ASSERT_EQ(cli_subscribe_qos(&w, &c, "d/#", 1), 1);
	n = cli_collect(&w, &c, got, POINTS + 1, 300);
	ASSERT_EQ(n, (u32)MQTT_BROKER_INFLIGHT);	/* nothing was acknowledged */
	for (u32 i = 0; i < n; i++)
	{
		ASSERT_EQ(got[i].qos, 1);
		ASSERT(got[i].id != 0);
	}
	for (u32 i = 0; i < n; i++)
		cli_send_ack(&c, MQTT_PUBACK, got[i].id);
	ASSERT_EQ(cli_collect(&w, &c, got, POINTS + 1, 300), (u32)(POINTS - MQTT_BROKER_INFLIGHT));
}

TEST(MqttBrokerRelaysAtTheLowerQosAndCompletesQos2)
{
	world_t		w;
	cli_t		from = { .fd = -1 };
	cli_t		to = { .fd = -1 };
	got_t		got;
	u8		type;
	u16		id;

	DEFER(world_stop, &w);
	DEFER(cli_close, &from);
	DEFER(cli_close, &to);
	ASSERT(world_start(&w, 1));
	cli_open(&w, &from, "from");
	cli_open(&w, &to, "to");
	ASSERT_EQ(cli_subscribe_qos(&w, &to, "x/#", 2), 2);

	cli_send_publish(&from, 1, 7, "x/one", "1");
	ASSERT(cli_publish(&w, &to, &got, WAIT_MS));
	ASSERT_EQ(got.qos, 1);				/* no more than it was published with */
	cli_send_ack(&to, MQTT_PUBACK, got.id);
	ASSERT(cli_ack(&w, &from, &type, &id, WAIT_MS));

	cli_send_publish(&from, 2, 8, "x/two", "2");
	ASSERT(cli_publish(&w, &to, &got, WAIT_MS));
	ASSERT_EQ(got.qos, 2);
	cli_send_ack(&to, MQTT_PUBREC, got.id);
	ASSERT(cli_ack(&w, &to, &type, &id, WAIT_MS));
	ASSERT_EQ(type, MQTT_PUBREL);
	ASSERT_EQ(id, got.id);
	cli_send_ack(&to, MQTT_PUBCOMP, id);
	ASSERT(cli_ping(&w, &to));
}

/* --- sessions that outlive their connection --- */

/* Connects with CleanSession=0; returns the session-present flag. */
static int
cli_resume(world_t* w, cli_t* c, const char* id)
{
	u8	frame[MQTT_CONNECT_MAX];
	u8	pkt[16];
	u32	len = mqtt_connect_frame(frame, sizeof(frame), id, NULL, NULL, 0, NULL, NULL, false);

	frame[9] &= (u8)~0x02;		/* the connect flags, behind "MQTT" and the level */
	memset(c, 0, sizeof(*c));
	c->fd = ts_connect_loopback(w->b.port, AF_INET, WAIT_MS);
	ASSERT(c->fd >= 0);
	ASSERT(ts_send_socket(c->fd, frame, len));
	ASSERT(cli_pkt(w, c, pkt, &len, WAIT_MS));
	ASSERT_EQ(pkt[0], MQTT_CONNACK);
	ASSERT_EQ(pkt[3], 0);
	return pkt[2];
}

TEST(MqttBrokerKeepsASessionForAClientThatIsAway)
{
	world_t		w;
	cli_t		sub = { .fd = -1 };
	cli_t		pub = { .fd = -1 };
	got_t		got[8];
	u16		unacked;
	u32		n;

	DEFER(world_stop, &w);
	DEFER(cli_close, &sub);
	DEFER(cli_close, &pub);
	ASSERT(world_start(&w, 1));
	{
		device_t*	d = add_device(&w, "d");

		(void)add_point(d, "level", VT_U16, 5);
	}
	cli_open(&w, &pub, "pub");
	ASSERT_EQ(cli_resume(&w, &sub, "kept"), 0);
	ASSERT_EQ(cli_subscribe_qos(&w, &sub, "x/#", 1), 1);
	ASSERT_EQ(cli_subscribe_qos(&w, &sub, "d/#", 1), 1);
	ASSERT(cli_publish(&w, &sub, &got[0], WAIT_MS));	/* the point's value */
	cli_send_ack(&sub, MQTT_PUBACK, got[0].id);
	cli_send_publish(&pub, 1, 1, "x/a", "one");
	ASSERT(cli_publish(&w, &sub, &got[0], WAIT_MS));
	unacked = got[0].id;					/* and it goes away without acknowledging */
	cli_close(&sub);
	pump(&w, 50);

	cli_send_publish(&pub, 1, 2, "x/b", "two");
	cli_send_publish(&pub, 0, 0, "x/c", "lost");		/* QoS 0 is not queued */
	set_value(w.devices[0], 0, 9);
	pump(&w, 50);

	ASSERT_EQ(cli_resume(&w, &sub, "kept"), 1);
	n = cli_collect(&w, &sub, got, 8, 300);
	ASSERT_EQ(n, 3u);
	ASSERT_EQ(strcmp(got[0].topic, "x/a"), 0);		/* sent again first, with its id */
	ASSERT_EQ(got[0].id, unacked);
	ASSERT(has(got, n, "x/b", "two", false));
	ASSERT(has(got, n, "d/level", "9", false));
	for (u32 i = 0; i < n; i++)
		cli_send_ack(&sub, MQTT_PUBACK, got[i].id);
	ASSERT(cli_ping(&w, &sub));
	cli_close(&sub);
	pump(&w, 50);

	/* a clean CONNECT forgets it */
	cli_open(&w, &sub, "kept");
	cli_close(&sub);
	pump(&w, 50);
	ASSERT_EQ(cli_resume(&w, &sub, "kept"), 0);
}

/* --- MQTT over WebSocket --- */

/* Sends @p n bytes as one masked frame whose first byte is @p head. */
static void
ws_send(int fd, u8 head, const u8* data, u32 n)
{
	u8	frame[256];

	ASSERT(n < 126);
	frame[0] = head;
	frame[1] = (u8)(0x80 | n);
	memcpy(frame + 2, "\x11\x22\x33\x44", 4);
	for (u32 i = 0; i < n; i++)
		frame[6 + i] = data[i] ^ frame[2 + (i & 3)];
	ASSERT(ts_send_socket(fd, frame, 6 + n));
}

/* Reads exactly @p n bytes. */
static bool
ws_recv(int fd, u8* out, u32 n)
{
	u64	end = os_now_ms() + WAIT_MS;
	u32	len = 0;

	while (len < n &&
	       os_now_ms() < end)
	{
		ssize_t	got = recv_now(fd, out + len, n - len);

		if (got == 0)
			return false;
		if (got > 0)
			len += (u32)got;
		else
			usleep(1000);
	}
	return len == n;
}

TEST(MqttBrokerTakesFramesCutAnywhereOverWebSocket)
{
	static const char	upgrade[] = "GET /mqtt HTTP/1.1\r\nHost: x\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
					    "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\nSec-WebSocket-Version: 13\r\n\r\n";
	static const u8		ping_req[] = { MQTT_PINGREQ, 0 };
	mqtt_broker_server_options_t o = { .address = "127.0.0.1", .port = 0, .broker = { .websocket = true } };
	broker_t		b;
	int			fd = -1;
	u8			connect[MQTT_CONNECT_MAX];
	u8			got[256];
	u32			len;
	u32			n = 0;

	DEFER(broker_stop, &b);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(broker_start_with(&b, &o));
	fd = connect_to(&b);
	ASSERT(ts_send_socket(fd, (const u8*)upgrade, 20));
	usleep(20000);
	ASSERT(ts_send_socket(fd, (const u8*)upgrade + 20, (u32)sizeof(upgrade) - 21));
	while (n < 4 || memcmp(got + n - 4, "\r\n\r\n", 4) != 0)	/* the 101 answer */
	{
		ASSERT(n < sizeof(got));
		ASSERT(ws_recv(fd, got + n, 1));
		n++;
	}
	ASSERT_EQ(memcmp(got, "HTTP/1.1 101", 12), 0);

	/* a CONNECT in two fragments, then a ping between two packets */
	len = mqtt_connect_frame(connect, sizeof(connect), "ws", NULL, NULL, 0, NULL, NULL, false);
	ws_send(fd, 0x02, connect, 3);
	ws_send(fd, 0x80, connect + 3, len - 3);
	ASSERT(ws_recv(fd, got, 6));
	ASSERT_EQ(got[0], 0x82);
	ASSERT_EQ(got[2], MQTT_CONNACK);
	ws_send(fd, 0x89, (const u8*)"hi", 2);
	ASSERT(ws_recv(fd, got, 4));
	ASSERT_EQ(got[0], 0x8A);
	ASSERT_EQ(memcmp(got + 2, "hi", 2), 0);
	ws_send(fd, 0x82, ping_req, sizeof(ping_req));
	ASSERT(ws_recv(fd, got, 4));
	ASSERT_EQ(got[2], MQTT_PINGRESP);

	/* a text frame is not MQTT */
	ws_send(fd, 0x81, ping_req, sizeof(ping_req));
	ASSERT(wait_closed(fd, WAIT_MS));
}

/* --- functions reached over MQTT --- */

static int
fixed_reply(void* user, device_t* dev, u8 unit, u8 code, const u8* data, u32 len, u8* reply, u32 cap, u32* reply_size)
{
	(void)user, (void)dev, (void)unit, (void)data, (void)cap;
	reply[0]    = (u8)('0' + code);
	reply[1]    = (u8)('0' + len);
	*reply_size = 2;
	return 0;
}

TEST(MqttCallFunctionMatchesTheTopicAndThePayload)
{
	static device_function_t	fc = { .name = "cmd", .mqtt_topic = "/cmd", .case_count = 1 };
	arena_t*			arena = ARENA_ALLOC();
	device_t*			dev;
	device_t*			hit = NULL;
	fault_decision_t		decision = { 0 };
	rng_t				rng = { 0 };
	u8				reply[DEVICE_FUNCTION_REPLY_MAX];
	int				n = 0;

	DEFER(ts_defer_arena_release, &arena);
	dev = device_new(arena, 0);
	ASSERT(dev != NULL);
	strcpy(dev->mqtt_prefix, "plant");
	fc.cases[0] = (struct device_function_case_t){ .mqtt = true, .prefix = "go", .prefix_len = 2,
						       .action = FUNCTION_REPLY, .reply = "ok", .reply_size = 2 };
	ASSERT(device_add_function(dev, &fc) == NULL);
	ASSERT(!mqtt_call_function(&dev, 1, &rng, "plant/other", 11, (const u8*)"go", 2, 0, &hit, &decision, reply,
				   sizeof(reply), &n));
	ASSERT(mqtt_call_function(&dev, 1, &rng, "plant/cmd", 9, (const u8*)"go now", 6, 0, &hit, &decision, reply,
				  sizeof(reply), &n));
	ASSERT(hit == dev);
	ASSERT_EQ(n, 2);
	ASSERT_EQ(memcmp(reply, "ok", 2), 0);
	ASSERT(mqtt_call_function(&dev, 1, &rng, "plant/cmd", 9, (const u8*)"stop", 4, 0, &hit, &decision, reply,
				  sizeof(reply), &n));
	ASSERT_EQ(n, -1);	/* no case: nothing to answer */
	ASSERT(device_find_function(dev, 0) == NULL);	/* no Modbus code reaches it */

	/* a callback is told it is no Modbus request by code 0 */
	dev->functions[0].fn = fixed_reply;
	ASSERT(mqtt_call_function(&dev, 1, &rng, "plant/cmd", 9, (const u8*)"abc", 3, 0, &hit, &decision, reply,
				  sizeof(reply), &n));
	ASSERT_EQ(n, 2);
	ASSERT_EQ(memcmp(reply, "03", 2), 0);
}
