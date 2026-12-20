/* The MQTT broker server (mqtt/broker_server over the TCP stream medium): the sessions of raw client
 * sockets. The broker steps on its own thread, the test is the client and speaks MQTT bytes with the
 * codec of util/mqtt_wire. */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include "mqtt/broker_server.h"
#include "os/os_time.h"
#include "util/mqtt_wire.h"
#include "util/step.h"
#include <arpa/inet.h>
#include <errno.h>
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

static void
close_fd(void* arg)
{
	int*	fd = arg;

	if (*fd >= 0)
		close(*fd);
	*fd = -1;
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

static bool
send_all(int fd, const u8* buf, u32 len)
{
	return ts_send_socket(fd, buf, len);
}

/* CONNECT with the client builder; returns the CONNACK return code, or -1 when there is no CONNACK. */
static int
connect_as(int fd, const char* id, const char* user, const char* pass, u16 keepalive)
{
	u8	frame[MQTT_CONNECT_MAX];
	u8	reply[8];
	u32	len = mqtt_connect_frame(frame, sizeof(frame), id, user, pass, keepalive);

	ASSERT(len > 0);
	ASSERT(send_all(fd, frame, len));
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

	return send_all(fd, req, sizeof(req)) &&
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

	if (!send_all(fd, frame, len) ||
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
	DEFER(close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT(fd >= 0);
	ASSERT_EQ(connect_as(fd, "plant-1", NULL, NULL, 30), 0);
	ASSERT(ping(fd));
	ASSERT(ping(fd));
	ASSERT(send_all(fd, bye, sizeof(bye)));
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
	/* level 4 with CleanSession=0 */
	static const u8	persistent[] = { MQTT_CONNECT, 13, 0, 4, 'M', 'Q', 'T', 'T', 4, 0x00, 0, 10, 0, 1, 'c' };
	char		long_id[MQTT_ID_MAX + 2];
	u8		reply[8];
	u32		len = 0;

	DEFER(broker_stop, &b);
	DEFER(close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));

	fd = connect_to(&b);
	ASSERT(send_all(fd, level3, sizeof(level3)));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(reply[0], MQTT_CONNACK);
	ASSERT_EQ(reply[3], 1);
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

	fd = connect_to(&b);
	ASSERT(send_all(fd, persistent, sizeof(persistent)));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(reply[3], 2);
	ASSERT_EQ(reply[2], 0);			/* session-present is always 0 */
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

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
		ASSERT(send_all(fd, frame, n));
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
	DEFER(close_fd, &fd);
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
			close_fd(&fd);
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
	DEFER(close_fd, &first);
	DEFER(close_fd, &second);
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
	DEFER(close_fd, &older);
	DEFER(close_fd, &newer);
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
	DEFER(close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));

	/* a packet before CONNECT */
	fd = connect_to(&b);
	ASSERT(send_all(fd, ping_req, sizeof(ping_req)));
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

	/* a malformed CONNECT */
	fd = connect_to(&b);
	ASSERT(send_all(fd, bad_connect, sizeof(bad_connect)));
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

	/* a second CONNECT */
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "c", NULL, NULL, 0), 0);
	len = mqtt_connect_frame(frame, sizeof(frame), "c", NULL, NULL, 0);
	ASSERT(send_all(fd, frame, len));
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

	/* a remaining length of more than four bytes */
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "c", NULL, NULL, 0), 0);
	ASSERT(send_all(fd, bad_length, sizeof(bad_length)));
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

	/* packets only a server may send, and a PINGREQ with a body */
	for (u32 i = 0; i < 3; i++)
	{
		const u8*	packet = i == 0 ? connack_from_client : i == 1 ? puback_from_client : ping_with_body;
		u32		n = i == 2 ? sizeof(ping_with_body) : 4;

		fd = connect_to(&b);
		ASSERT_EQ(connect_as(fd, "c", NULL, NULL, 0), 0);
		ASSERT(send_all(fd, packet, n));
		ASSERT_MSG(wait_closed(fd, WAIT_MS), "packet %u", i);
		close_fd(&fd);
	}
}

TEST(MqttBrokerClosesAConnectionThatNeverSendsConnect)
{
	broker_t	b;
	int		fd = -1;

	DEFER(broker_stop, &b);
	DEFER(close_fd, &fd);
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
	DEFER(close_fd, &silent);
	DEFER(close_fd, &pinging);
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
	DEFER(close_fd, &fd);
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
		frame[n++] = 1;				/* QoS 1 asked: 0 is granted */
		mqtt_string(frame, &n, "a/#/c", 5);
		frame[n++] = 0;
		mqtt_string(frame, &n, "#", 1);
		frame[n++] = 0;
		frame[1] = (u8)(n - 2);
		ASSERT(send_all(fd, frame, n));
		ASSERT(recv_packet(fd, reply, &len));
		ASSERT_EQ(len, 7);
		ASSERT_EQ(reply[0], MQTT_SUBACK);
		ASSERT_EQ(reply[3], 7);
		ASSERT_EQ(reply[4], 0);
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
	ASSERT(send_all(fd, frame, len));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(len, 4);
	ASSERT_EQ(reply[0], MQTT_UNSUBACK);
	ASSERT_EQ(reply[3], 41);
	ASSERT_EQ(subscribe(fd, 42, "one/more"), 0);
	len = mqtt_subscribe_frame(frame, sizeof(frame), 43, "never/subscribed", true);
	ASSERT(send_all(fd, frame, len));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(reply[0], MQTT_UNSUBACK);
	ASSERT(ping(fd));
}

TEST(MqttBrokerCountsPublishesAcknowledgesQos1AndRefusesWhatItCannotTake)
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
	DEFER(close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "pub", NULL, NULL, 0), 0);

	len = mqtt_publish_frame(frame, sizeof(frame), "a/b", (const u8*)"7", 1, false);
	ASSERT(send_all(fd, frame, len));		/* QoS 0: no answer, so the next packet is the PINGRESP */
	ASSERT(ping(fd));
	ASSERT(send_all(fd, qos1, sizeof(qos1)));
	ASSERT(recv_packet(fd, reply, &len));
	ASSERT_EQ(len, 4);
	ASSERT_EQ(reply[0], MQTT_PUBACK);
	ASSERT_EQ(reply[2], 1);
	ASSERT_EQ(reply[3], 2);
	close_fd(&fd);

	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "pub2", NULL, NULL, 0), 0);
	ASSERT(send_all(fd, qos2, sizeof(qos2)));
	ASSERT(wait_closed(fd, WAIT_MS));
	close_fd(&fd);

	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "pub3", NULL, NULL, 0), 0);
	ASSERT(send_all(fd, wildcard, sizeof(wildcard)));
	ASSERT(wait_closed(fd, WAIT_MS));
	broker_stop(&b);
	ASSERT_EQ(b.server.adapter.publishes_in, 2);
}

TEST(MqttBrokerClosesAClientThatSendsAPacketLargerThanItsBuffer)
{
	broker_t	b;
	int		fd = -1;
	static u8	big[2100];
	u32		n = 0;

	DEFER(broker_stop, &b);
	DEFER(close_fd, &fd);
	ASSERT(broker_start(&b, NULL, NULL));
	fd = connect_to(&b);
	ASSERT_EQ(connect_as(fd, "big", NULL, NULL, 0), 0);
	/* a PUBLISH of a 2000-byte payload: remaining length 2005 as a two-byte varint */
	big[n++] = MQTT_PUBLISH;
	n += mqtt_varint(2 + 3 + 2000, big + n);
	mqtt_string(big, &n, "a/b", 3);
	memset(big + n, 'x', 2000);
	n += 2000;
	ASSERT(send_all(fd, big, n));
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
	u32			len = mqtt_connect_frame(frame, sizeof(frame), "tls-client", NULL, NULL, 30);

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
