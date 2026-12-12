/* The MQTT client (elk_client_mqtt_read()/elk_client_mqtt_publish() on an ELK_TRANSPORT_MQTT client) against a
 * stub broker on its own thread: it answers CONNECT, SUBSCRIBE (with the retained message it was
 * given), UNSUBSCRIBE and PINGREQ, and records every PUBLISH. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include "elk.h"
#include "os/os_time.h"
#include "util/mqtt_wire.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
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
	u8		connack_code;	/* return code of the CONNACK */
	bool		refuse_subscribe;
	bool		drop_second_request;	/* closes the first connection when its second request arrives */
	char		retained_topic[RETAINED_MAX][TEXT_MAX];
	char		retained_payload[RETAINED_MAX][TEXT_MAX];
	u32		retained_count;
	char		topics[RECORDS_MAX][TEXT_MAX];
	char		payloads[RECORDS_MAX][TEXT_MAX];
	char		client_id[TEXT_MAX];
};

static bool
recv_all(broker_t* b, int fd, u8* buf, u32 n)
{
	u32	got = 0;

	while (got < n)
	{
		struct pollfd	p = { .fd = fd, .events = POLLIN };
		ssize_t		rc;

		if (atomic_load(&b->stop))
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
	u32	n = mqtt_publish_frame(frame, sizeof(frame), topic, (const u8*)payload, (u32)strlen(payload));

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
	while (read_packet(b, fd, &first, body, &len))
	{
		switch (first & 0xF0)
		{
		case 0x10:
		{
			u8	connack[4] = { 0x20, 0x02, 0x00, b->connack_code };
			u32	id_len = (u32)body[10] << 8 | body[11];

			memcpy(b->client_id, body + 12, id_len);
			b->client_id[id_len] = '\0';
			ts_send_socket(fd, connack, sizeof(connack));
			if (b->connack_code)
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
			for (u32 i = 0; i < b->retained_count; i++)
				if (strcmp(topic, b->retained_topic[i]) == 0)
					send_publish(fd, topic, b->retained_payload[i]);
		} break;
		case 0xA0:
		{
			u8	unsuback[4] = { 0xB0, 0x02, body[0], body[1] };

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

static elk_client_t*
mqtt_client(const broker_t* b, const char* id)
{
	elk_client_options_t	o = elk_client_options_defaults();
	elk_client_t*		c = NULL;

	o.transport  = ELK_TRANSPORT_MQTT;
	o.port       = b->port;
	o.timeout_ms = 2000;
	o.client_id  = id;
	elk_client_open(&o, &c);
	return c;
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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_BOOL);
	ASSERT_EQ(v.value.as_bool);
	t = topic_target("plant/bit", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(!v.value.as_bool);
	t = topic_target("plant/count", ELK_TYPE_U32);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_U32);
	ASSERT_EQ(v.value.as_u32, 70000);
	t = topic_target("plant/offset", ELK_TYPE_S16);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_S16);
	ASSERT_EQ(v.value.as_s16, -1234);
	t = topic_target("plant/big", ELK_TYPE_U64);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u64 == 18446744073709551615ull);
	t = topic_target("plant/min", ELK_TYPE_S64);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_s64 == INT64_MIN);
	t = topic_target("plant/temp", ELK_TYPE_F32);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_F32);
	ASSERT_EQ(v.value.as_f32 == 21.5f);
	t = topic_target("plant/name", ELK_TYPE_STRING);
	v = (elk_value_t){ .text = text, .text_size = sizeof(text) };
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.type, ELK_TYPE_STRING);
	ASSERT_EQ(text, "boiler");
	v.text_size = 4;
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_INVALID);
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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_NO_VALUE);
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
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/offset", ELK_TYPE_S32);
	v = (elk_value_t)ELK_S32(-70000);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/big", ELK_TYPE_U64);
	v = (elk_value_t)ELK_U64(18446744073709551615ull);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/temp", ELK_TYPE_F32);
	v = (elk_value_t)ELK_F32(0.1f);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &v), ELK_OK);
	v = (elk_value_t)ELK_F32(7.0f);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &v), ELK_OK);
	t = topic_target("plant/set/name", ELK_TYPE_STRING);
	v = (elk_value_t)ELK_TEXT("pump 2");
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &v), ELK_OK);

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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/word", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/big", ELK_TYPE_U16);		/* 70000 does not fit */
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_FRAME);
	t = topic_target("plant/frac", ELK_TYPE_S16);		/* a fraction into an integer */
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_FRAME);
	/* Arguments: no topic, a wildcard, no type. */
	t = (elk_target_t){ .type = ELK_TYPE_U16 };
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_INVALID);
	t = topic_target("plant/+", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_INVALID);
	t = topic_target("plant/#", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &ELK_U16(1)), ELK_ERR_INVALID);
	/* A value that does not fit the type is refused before anything is sent. */
	t = topic_target("plant/set/x", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &ELK_U32(65536)), ELK_ERR_INVALID);	/* another type than the target */
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &ELK_F32(1.5f)), ELK_ERR_INVALID);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &ELK_BOOL(true)), ELK_ERR_INVALID);
	ASSERT_EQ(atomic_load(&b.records), 0);
	/* The Modbus calls are not for this client. */
	ASSERT_EQ(elk_client_read_holding_registers(c, 1, 0, 1, regs), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_client_last_error(c), "MQTT") != NULL);
	/* And the MQTT calls are not for a Modbus client. */
	{
		elk_client_t* modbus = NULL;
		elk_client_options_t o = elk_client_options_defaults();

		ASSERT_EQ(elk_client_open(&o, &modbus), ELK_OK);
		DEFER(ts_defer_client_close, &modbus);
		t = topic_target("plant/a", ELK_TYPE_U16);
		ASSERT_EQ(elk_client_mqtt_read(modbus, &t, &v), ELK_ERR_INVALID);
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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_IO);
	ASSERT_EQ(strstr(elk_client_last_error(c), "return code 5") != NULL);
	ASSERT_EQ(elk_client_mqtt_publish(c, &t, &ELK_U16(1)), ELK_ERR_IO);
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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_IO);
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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(atomic_load(&b.connects), 1);
	/* The broker closes the connection when the second request arrives: the call is repeated once
	 * on a new connection. */
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 5);
	ASSERT_EQ(atomic_load(&b.connects), 2);
}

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
	ASSERT_EQ(elk_client_mqtt_read(c, &t, &v), ELK_ERR_IO);
	o.client_id = "";
	ASSERT_EQ(elk_client_open(&o, &c), ELK_ERR_INVALID);
}
