/* The MQTT client (elk_client_read()/elk_client_write() on an XPORT_MQTT client) against a
 * stub broker on its own thread: it answers CONNECT, SUBSCRIBE (with the retained message it was
 * given), UNSUBSCRIBE and PINGREQ, and records every PUBLISH. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/mqtt_broker.h"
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
#ifndef _WIN32
#include <fcntl.h>
#endif
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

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
#ifdef _WIN32
	u_long on = 1;

	(void)ioctlsocket((SOCKET)fd, FIONBIO, &on);
#else
	fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK);
#endif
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
					{
						struct pollfd wait = { .fd = fd, .events = POLLIN | POLLOUT };

						poll(&wait, 1, 20);
					}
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
mqtt_client_retaining(const mqtt_broker_t* b, const char* id, bool retain)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*		c = NULL;

	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
	o.link.tcp.port       = b->port;
	o.timeout_ms = 2000;
	o.mqtt.client_id  = id;
	o.mqtt.retain     = retain;
	elk_client_open(&o, &c);
	return c;
}

static elk_client_t*
mqtt_client_as(const mqtt_broker_t* b, const char* user, const char* pass)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*		c = NULL;

	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
	o.link.tcp.port       = b->port;
	o.timeout_ms = 2000;
	o.mqtt.username   = user;
	o.mqtt.password   = pass;
	elk_client_open(&o, &c);
	return c;
}

static elk_client_t*
mqtt_client(const mqtt_broker_t* b, const char* id)
{
	return mqtt_client_retaining(b, id, false);
}

static elk_target_t
topic_target(const char* topic, elk_value_type_t type)
{
	return (elk_target_t){ .ids[1] = ELK_MQTT(topic), .type = type };
}

TEST(MqttClientReadsRetainedValuesOfEveryType)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t;
	char		text[32];

	mqtt_broker_retain(&b, "plant/flag", "true");
	mqtt_broker_retain(&b, "plant/bit", "0");
	mqtt_broker_retain(&b, "plant/count", "70000");
	mqtt_broker_retain(&b, "plant/offset", "-1234");
	mqtt_broker_retain(&b, "plant/big", "18446744073709551615");
	mqtt_broker_retain(&b, "plant/min", "-9223372036854775808");
	mqtt_broker_retain(&b, "plant/temp", "21.5");
	mqtt_broker_retain(&b, "plant/name", "boiler");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "reader-1");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);

	t = topic_target("plant/flag", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_BOOL);
	ASSERT_EQ(v.value.as_bool);
	t = topic_target("plant/bit", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(!v.value.as_bool);
	t = topic_target("plant/count", ELK_TYPE_U32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_U32);
	ASSERT_EQ(v.value.as_u32, 70000);
	t = topic_target("plant/offset", ELK_TYPE_S16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_S16);
	ASSERT_EQ(v.value.as_s16, -1234);
	t = topic_target("plant/big", ELK_TYPE_U64);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u64 == 18446744073709551615ull);
	t = topic_target("plant/min", ELK_TYPE_S64);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_s64 == INT64_MIN);
	t = topic_target("plant/temp", ELK_TYPE_F32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_F32);
	ASSERT_EQ(v.value.as_f32 == 21.5f);
	t = topic_target("plant/name", ELK_TYPE_STRING);
	v = (elk_value_t){ .text = text, .text_capacity = sizeof(text) };
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_STRING);
	ASSERT_EQ(text, "boiler");
	v.text_capacity = 4;
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_INVALID);
	/* One connection served every call, under the client id. */
	ASSERT_EQ(atomic_load(&b.connects), 1);
	ASSERT_EQ(b.client_id, "reader-1");
}

TEST(MqttClientAnswersAtOnceWhenNothingIsRetained)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/none", ELK_TYPE_U16);
	u64		start;

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, NULL);
	DEFER(ts_defer_client_close, &c);
	start = os_now_ms();
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_NO_VALUE);
	ASSERT_EQ(os_now_ms() - start < 1000);		/* not the 2000 ms timeout */
	ASSERT_EQ(strstr(elk_client_last_error(c), "plant/none") != NULL);
	ASSERT_EQ(b.client_id, "elk-client");
}

TEST(MqttClientWritesValuesAsText)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t;

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "writer");
	DEFER(ts_defer_client_close, &c);

	t = topic_target("plant/set/flag", ELK_TYPE_BOOL);
	v = (elk_value_t)ELK_BOOL(true);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/offset", ELK_TYPE_S32);
	v = (elk_value_t)ELK_S32(-70000);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/big", ELK_TYPE_U64);
	v = (elk_value_t)ELK_U64(18446744073709551615ull);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/temp", ELK_TYPE_F32);
	v = (elk_value_t)ELK_F32(0.1f);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	v = (elk_value_t)ELK_F32(7.0f);
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/name", ELK_TYPE_STRING);
	v = (elk_value_t)ELK_TEXT("pump 2");
	ASSERT_EQ(elk_client_write(c, &t, &v), ELK_OK);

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
	mqtt_broker_t	b = { 0 };
	elk_target_t	t = topic_target("plant/set/flag", ELK_TYPE_BOOL);
	elk_value_t	v = (elk_value_t)ELK_BOOL(true);
	elk_client_t*	plain;
	elk_client_t*	retaining;

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	plain = mqtt_client(&b, "plain");
	ASSERT_EQ(elk_client_write(plain, &t, &v), ELK_OK);
	elk_client_close(plain);	/* the stub broker serves one connection at a time */
	retaining = mqtt_client_retaining(&b, "retaining", true);
	DEFER(ts_defer_client_close, &retaining);
	ASSERT_EQ(elk_client_write(retaining, &t, &v), ELK_OK);

	ASSERT_EQ(atomic_load(&b.records), 2);
	ASSERT_EQ(b.retained[0], false);
	ASSERT_EQ(b.retained[1], true);
}

TEST(MqttClientRefusesWhatDoesNotFit)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t;
	uint16_t	regs[1];

	mqtt_broker_retain(&b, "plant/word", "hello");
	mqtt_broker_retain(&b, "plant/big", "70000");
	mqtt_broker_retain(&b, "plant/frac", "2.5");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "strict");
	DEFER(ts_defer_client_close, &c);

	/* A payload that is not the type: a malformed answer, nothing stored. */
	t = topic_target("plant/word", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/word", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/big", ELK_TYPE_U16);		/* 70000 does not fit */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/frac", ELK_TYPE_S16);		/* a fraction into an integer */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_FRAME);
	/* Arguments: no topic, a wildcard, no type. */
	t = (elk_target_t){ .type = ELK_TYPE_U16 };
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_INVALID);
	t = topic_target("plant/+", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_INVALID);
	t = topic_target("plant/#", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(c, &t, &ELK_U16(1)), ELK_ERR_INVALID);
	/* A value that does not fit the type is refused before anything is sent. */
	t = topic_target("plant/set/x", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(c, &t, &ELK_U32(65536)), ELK_ERR_INVALID);	/* another type than the target */
	ASSERT_EQ(elk_client_write(c, &t, &ELK_F32(1.5f)), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_write(c, &t, &ELK_BOOL(true)), ELK_ERR_INVALID);
	ASSERT_EQ(atomic_load(&b.records), 0);
	/* The Modbus calls are not for this client. */
	ASSERT_EQ(ts_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_client_last_error(c), "MQTT") != NULL);
	/* And a topic alone is no target for a Modbus client. */
	{
		elk_client_t* modbus = NULL;
		elk_client_options_t o = { 0 };

		ASSERT_EQ(elk_client_open(&o, &modbus), ELK_OK);
		DEFER(ts_defer_client_close, &modbus);
		t = topic_target("plant/a", ELK_TYPE_U16);
							/* only a topic: no Modbus id */
		ASSERT_EQ(elk_client_read(modbus, &t, &v), ELK_ERR_INVALID);
	}
}

TEST(MqttClientReportsBrokerFailures)
{
	mqtt_broker_t	b = { .connack_code = 5 };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/a", ELK_TYPE_U16);

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "refused");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "return code 5") != NULL);
	ASSERT_EQ(elk_client_write(c, &t, &ELK_U16(1)), ELK_ERR_IO);
}

TEST(MqttClientSendsItsCredentialsAndReportsARefusal)
{
	mqtt_broker_t		b = { .want_user = "operator", .want_pass = "s3cret" };
	elk_client_t*		c;
	elk_client_options_t	o = { 0 };
	elk_value_t		v;
	elk_target_t		t = topic_target("plant/a", ELK_TYPE_U16);

	mqtt_broker_retain(&b, "plant/a", "5");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));

	c = mqtt_client_as(&b, "operator", "s3cret");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(b.user, "operator");
	ASSERT_EQ(b.pass, "s3cret");
	elk_client_close(c);

	c = mqtt_client_as(&b, "operator", "wrong");
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "return code 4: bad user name or password") != NULL);
	elk_client_close(c);

	/* A password without a user name, or a credential past 127 bytes, is no client at all. */
	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
	o.mqtt.password  = "x";
	c = NULL;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
	ASSERT(c == NULL);
}

TEST(MqttClientSubscribeRefused)
{
	mqtt_broker_t	b = { .refuse_subscribe = true };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/a", ELK_TYPE_U16);

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "nosub");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "refused to subscribe") != NULL);
}

TEST(MqttClientConnectsAgainAfterTheBrokerDropsIt)
{
	mqtt_broker_t	b = { .drop_second_request = true };
	elk_client_t*	c;
	elk_value_t	v;
	elk_target_t	t = topic_target("plant/n", ELK_TYPE_U16);

	mqtt_broker_retain(&b, "plant/n", "5");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "again");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(atomic_load(&b.connects), 1);
	/* The broker closes the connection when the second request arrives: the call is repeated once
	 * on a new connection. */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 5);
	ASSERT_EQ(atomic_load(&b.connects), 2);
}

#if WITH_TLS
TEST(MqttClientTalksTlsAndChecksTheServer)
{
	mqtt_broker_t		b = { 0 };
	tls_proxy_t		proxy = { .fd = -1 };
	elk_client_options_t	o = { 0 };
	elk_client_t*		c = NULL;
	elk_value_t		v;
	elk_target_t		t = topic_target("plant/a", ELK_TYPE_U16);

	mqtt_broker_retain(&b, "plant/a", "5");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	DEFER(proxy_stop, &proxy);
	ASSERT_EQ(proxy_start(&proxy, b.port));

	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
	o.link.tcp.port        = proxy.port;
	o.timeout_ms  = 2000;
	o.link.tcp.tls.enabled = true;
	o.link.tcp.tls.ca_certificate = "tests/tls/ca.pem";
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 5);
	elk_client_close(c);
	c = NULL;

	/* A client that does not trust the certificate gets no value. */
	o.link.tcp.tls.ca_certificate = NULL;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "TLS") != NULL);
}
#endif

TEST(MqttClientNeedsABroker)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*		c = NULL;
	elk_value_t		v;
	elk_target_t		t = topic_target("plant/a", ELK_TYPE_U16);

	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MQTT;
	o.link.tcp.port       = ts_free_port();		/* nothing listens */
	o.timeout_ms = 300;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_IO);
	o.mqtt.client_id = "";
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
}

/* A client of the fixture's broker with a mailbox that its subscriptions feed. */
static elk_target_t
filter_target(const char* filter, elk_value_type_t type)
{
	return (elk_target_t){ .ids[1] = ELK_MQTT(filter), .type = type };
}

TEST(MqttSubscribeFeedsOneMailboxFromManyTopicsInOrder)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	temps = filter_target("plant/+/temp", ELK_TYPE_F32);
	elk_target_t	flag = filter_target("plant/flag", ELK_TYPE_BOOL);
	elk_target_t	name = filter_target("plant/name", ELK_TYPE_STRING);

	mqtt_broker_retain(&b, "plant/a/temp", "21.5");
	mqtt_broker_retain(&b, "plant/flag", "true");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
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
	mqtt_broker_push(&b, "plant/b/temp", "19");
	mqtt_broker_push(&b, "plant/name", "boiler");
	mqtt_broker_push(&b, "plant/a/temp", "22.25");
	mqtt_broker_push(&b, "plant/other", "ignored");		/* no subscription matches */
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/b/temp");
	ASSERT_EQ(m.value.value.as_f32 == 19.0f);
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.topic, "plant/name");
	ASSERT_EQ(m.value.type, ELK_TYPE_STRING);
	ASSERT_EQ(m.value.text, NULL);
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
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);
	char		payload[16];

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "sub-2");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);
	ASSERT_EQ(elk_client_subscribe(c, &n, mb), ELK_OK);

	/* 70 messages reach the client before the host looks at the mailbox: the 6 oldest are dropped. */
	for (int i = 1; i <= 70; i++)
	{
		snprintf(payload, sizeof(payload), "%d", i);
		mqtt_broker_push(&b, "plant/n", payload);
	}
	ASSERT_EQ(elk_client_write(c, &(elk_target_t){ .ids[1] = ELK_MQTT("plant/x"), .type = ELK_TYPE_U16 }, &ELK_U16(1)), ELK_OK);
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
	mqtt_broker_push(&b, "plant/n", "abc");
	mqtt_broker_push(&b, "plant/n", "70000");
	mqtt_broker_push(&b, "plant/n", "8");
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 8);
	ASSERT_EQ(elk_mailbox_dropped(mb), 8);
}

TEST(MqttUnsubscribeStopsTheMessagesAndTellsTheBroker)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
	c = mqtt_client(&b, "sub-3");
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	DEFER(ts_defer_mailbox_destroy, &mb);
	ASSERT_EQ(elk_client_subscribe(c, &n, mb), ELK_OK);
	mqtt_broker_push(&b, "plant/n", "1");
	ASSERT_EQ(elk_mailbox_receive(mb, 2000, &m), ELK_OK);
	ASSERT_EQ(elk_client_unsubscribe(c, &n, mb), ELK_OK);
	ASSERT_EQ(atomic_load(&b.unsubscribes), 1);
	mqtt_broker_push(&b, "plant/n", "2");
	ASSERT_EQ(elk_client_write(c, &(elk_target_t){ .ids[1] = ELK_MQTT("plant/x"), .type = ELK_TYPE_U16 }, &ELK_U16(1)), ELK_OK);
	ASSERT_EQ(elk_mailbox_receive(mb, 0, &m), ELK_ERR_INVALID);	/* nothing feeds it any more */
	ASSERT_EQ(elk_client_unsubscribe(c, &n, mb), ELK_ERR_INVALID);	/* not subscribed */
}

TEST(MqttSubscriptionsComeBackWhenTheConnectionIsLost)
{
	mqtt_broker_t	b = { 0 };
	elk_client_t*	c;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);

	mqtt_broker_retain(&b, "plant/n", "5");
	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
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
	mqtt_broker_t	b = { .refuse_subscribe = true };
	elk_client_t*	c;
	elk_client_t*	modbus = NULL;
	elk_client_options_t o = { 0 };
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	t = filter_target("plant/n", ELK_TYPE_U16);
	char		filter[16];

	DEFER(mqtt_broker_stop, &b);
	ASSERT_EQ(mqtt_broker_start(&b));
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
		ASSERT_EQ(elk_client_subscribe(c, &(elk_target_t){ .ids[1] = ELK_MQTT(filter), .type = ELK_TYPE_U16 }, mb), ELK_OK);
	}
	ASSERT_EQ(elk_client_subscribe(c, &(elk_target_t){ .ids[1] = ELK_MQTT("plant/9"), .type = ELK_TYPE_U16 }, mb), ELK_ERR_INVALID);
}

TEST(MqttMailboxAndClientMayEndInEitherOrder)
{
	mqtt_broker_t	b = { 0 };
	mqtt_broker_t	b2 = { 0 };
	elk_client_t*	first;
	elk_client_t*	second;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	elk_target_t	n = filter_target("plant/n", ELK_TYPE_U16);

	mqtt_broker_retain(&b, "plant/n", "3");
	mqtt_broker_retain(&b2, "plant/n", "4");
	DEFER(mqtt_broker_stop, &b);
	DEFER(mqtt_broker_stop, &b2);
	ASSERT_EQ(mqtt_broker_start(&b));
	ASSERT_EQ(mqtt_broker_start(&b2));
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
	ASSERT_EQ(elk_client_write(second, &(elk_target_t){ .ids[1] = ELK_MQTT("plant/x"), .type = ELK_TYPE_U16 }, &ELK_U16(1)), ELK_OK);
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
