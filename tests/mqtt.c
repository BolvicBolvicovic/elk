/* MQTT publisher: elk connects to a broker (a stub TCP server on its own thread), publishes the
 * MQTT-mapped points when they change, and maps the device faults onto the publish. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/mqtt_broker.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#if WITH_TLS
#include "tests/tests_utils/tls_proxy.h"
#endif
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

/* The MQTT topic prefix of a device, the one id the tests change. */
static elk_result_t
set_prefix(const char* device, const char* prefix)
{
	return elk_set_ids(ts_ctx, device, NULL, &ELK_MQTT(prefix), 1, ELK_IDS_MERGE);
}

enum
{
	WAIT_MS = 3000,
};

/* Loads `text` into a new context; NULL with `error` filled when it does not load. */
static elk_t*
load(const char* text, char* error, size_t cap, elk_options_t* loaded)
{
	elk_t* ctx = NULL;

	if (ts_load_config(&ctx, ELK_CONFIG_TEXT, text, loaded) != ELK_OK)
	{
		snprintf(error, cap, "%s", ts_load_error());
		return NULL;
	}
	return ctx;
}

/* Steps the context until `b` has recorded a publish of `topic` with `payload`. */
static bool
wait_publish(elk_t* ctx, mqtt_broker_t* b, const char* topic, const char* payload, u32 timeout_ms)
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

/* A context and an endpoint that serve the device, with a remote at `port` (`remote_options` goes
 * inside its (mqtt ...), `remote_extra` after it), so elk_step() drives the remote. */
static elk_t*
start_context_at(u16 port, const char* remote_options, const char* remote_extra, const char* device)
{
	char		text[8192];
	char		error[256] = "";
	elk_t*		ctx;
	elk_options_t	loaded;
	const char*	ep = NULL;

	snprintf(text, sizeof(text),
		 "(endpoint \"ep\" (address \"127.0.0.1\") (port %u))\n"
		 "(remote \"broker\" (mqtt %s) (address \"127.0.0.1\") (port %u) %s)\n%s\n",
		 ts_free_port(), remote_options, (unsigned)port, remote_extra, device);
	ctx = load(text, error, sizeof(error), &loaded);
	ASSERT_MSG(ctx != NULL, "%s", error);
	if (!ctx)
		return NULL;
	ASSERT_EQ(ts_endpoint_create_from_config(ctx, &loaded, &ep), ELK_OK);
	return ctx;
}

/* A broker, a context and an endpoint that serves the device, so elk_step() drives the remote. */
static elk_t*
start_context_with(mqtt_broker_t* b, const char* remote_options, const char* device)
{
	return start_context_at(b->port, remote_options, "", device);
}

static elk_t*
start_context(mqtt_broker_t* b, const char* device)
{
	return start_context_with(b, "", device);
}

static const char*
counter_topic(mqtt_broker_t* b, char* out, size_t cap)
{
	snprintf(out, cap, "127.0.0.1:%u/boiler/counter", (unsigned)b->port);
	return out;
}

TEST(MqttPublishesOnConnectAndOnChange)
{
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		topic[160];
	char		temp[160];

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
			    " (access read-only))\n"
			    "  (point \"counter\" (id (modbus (holding 2)) (mqtt \"/counter\")) (type u16) (ramp (from 0) (to 2) (step 1) (every-ms 100))\n"
			    " (access read-only)))");
	DEFER(ts_defer_destroy, &ctx);

	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)broker.port);
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS), "no temperature publish");
	ASSERT(wait_publish(ctx, &broker, counter_topic(&broker, temp, sizeof(temp)), "1", WAIT_MS));
	ASSERT(atomic_load(&broker.connected));
	ASSERT_MSG(strcmp(broker.client_id, "broker") == 0, "client id: %s", broker.client_id);
}

TEST(MqttFunctionsAreCalledThroughAPublisherThatSubscribes)
{
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		call[160];
	char		reply[160];
	u64		deadline;

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context_with(&broker, "(subscribe #t)",
				 "(device \"pump\" (id (modbus 1) (mqtt \"/pump\"))\n"
				 "  (point \"count\" (id (modbus (holding 0)) (mqtt \"/count\")) (static 5))\n"
				 "  (function \"reset\" (id (modbus #x42) (mqtt \"/reset\"))\n"
				 "    (on (modbus \"\") (echo))\n"
				 "    (on (mqtt \"now\") (set! (holding 0) 0) (reply \"done\"))))");
	DEFER(ts_defer_destroy, &ctx);

	deadline = os_now_ms() + WAIT_MS;
	while (atomic_load(&broker.subscribes) == 0 &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 5);
	ASSERT(atomic_load(&broker.subscribes) > 0);
	snprintf(call, sizeof(call), "127.0.0.1:%u/pump/reset", (unsigned)broker.port);
	snprintf(reply, sizeof(reply), "127.0.0.1:%u/pump/reset/response", (unsigned)broker.port);
	mqtt_broker_push(&broker, call, "now");
	ASSERT_MSG(wait_publish(ctx, &broker, reply, "done", WAIT_MS), "no reply to the call");
	snprintf(call, sizeof(call), "127.0.0.1:%u/pump/count", (unsigned)broker.port);
	ASSERT_MSG(wait_publish(ctx, &broker, call, "0", WAIT_MS), "the statements of the case did not run");
}

TEST(MqttRetainFlagIsClearUnlessTheRemoteAsksForIt)
{
	static const char*	DEVICE =
		"(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
		"  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
		" (access read-only)))";
	static const char*	OPTIONS[] = { "", "(retain #t)" };
	char			topic[160];

	for (u32 i = 0; i < 2; i++)
	{
		mqtt_broker_t	broker = { 0 };
		elk_t*		ctx;

		ASSERT(mqtt_broker_start(&broker));
		DEFER(mqtt_broker_stop, &broker);
		ctx = start_context_with(&broker, OPTIONS[i], DEVICE);
		DEFER(ts_defer_destroy, &ctx);
		snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)broker.port);
		ASSERT_MSG(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS), "no publish, retain option %u", i);
		ASSERT_EQ(broker.retained[0], i == 1);
	}
}

TEST(MqttPublisherSendsTheCredentialsOfItsRemote)
{
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		topic[160];

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context_with(&broker, "(username \"operator\") (password \"s3cret\")",
				 "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
				 "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
				 " (access read-only)))");
	DEFER(ts_defer_destroy, &ctx);
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)broker.port);
	ASSERT(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS));
	ASSERT_EQ(broker.user, "operator");
	ASSERT_EQ(broker.pass, "s3cret");
}

#if WITH_TLS
static const char	TLS_DEVICE[] =
	"(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
	"  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
	" (access read-only)))";

/* Steps the context for `ms` and says whether the broker got a CONNECT or a publish. */
static bool
broker_heard_from(elk_t* ctx, mqtt_broker_t* b, u32 ms)
{
	u64	deadline = os_now_ms() + ms;

	while (os_now_ms() < deadline)
		(void)elk_step(ctx, 5);
	return atomic_load(&b->connected) ||
	       atomic_load(&b->records) > 0;
}

TEST(MqttPublisherPublishesOverTls)
{
	mqtt_broker_t	broker = { 0 };
	tls_proxy_t	proxy = { .fd = -1 };
	elk_t*		ctx;
	elk_remote_info_t info;
	char		topic[160];

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	DEFER(tls_proxy_stop, &proxy);
	ASSERT(tls_proxy_start(&proxy, broker.port));
	ctx = start_context_at(proxy.port, "(username \"operator\") (password \"s3cret\")",
			       "(tls (ca-certificate \"tests/tls/ca.pem\"))", TLS_DEVICE);
	DEFER(ts_defer_destroy, &ctx);
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)proxy.port);
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS), "no publish through TLS");
	ASSERT_EQ(broker.client_id, "broker");
	ASSERT_EQ(broker.user, "operator");
	ASSERT_EQ(broker.pass, "s3cret");
	ASSERT_EQ(elk_remote_info(ctx, "broker", &info), ELK_OK);
	ASSERT(info.ok);
}

TEST(MqttPublisherReconnectsOverTlsAfterTheBrokerDropsIt)
{
	mqtt_broker_t	broker = { 0 };
	tls_proxy_t	proxy = { .fd = -1 };
	elk_t*		ctx;
	char		topic[160];
	u32		before;
	u64		deadline;

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	DEFER(tls_proxy_stop, &proxy);
	ASSERT(tls_proxy_start(&proxy, broker.port));
	ctx = start_context_at(proxy.port, "", "(tls (ca-certificate \"tests/tls/ca.pem\"))", TLS_DEVICE);
	DEFER(ts_defer_destroy, &ctx);
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)proxy.port);
	ASSERT(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS));
	before = atomic_load(&broker.records);
	atomic_store(&broker.drop, true);
	/* A connection is publishing everything again once it is up, so a new record means the
	 * session was rebuilt: handshake, CONNECT, CONNACK. */
	deadline = os_now_ms() + 8000;
	while (atomic_load(&broker.records) == before &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 5);
	ASSERT_MSG(atomic_load(&broker.records) > before, "no publish after the reconnect");
	ASSERT_EQ(atomic_load(&broker.connects), 2);
}

TEST(MqttPublisherDoesNotPublishToAServerItDoesNotTrust)
{
	static const char* const REMOTES[] = {
		"(tls)",					/* the system store does not know the test CA */
		"(tls (ca-certificate \"tests/tls/ca.pem\") (server-name \"other.example\"))",
	};
	mqtt_broker_t	broker = { 0 };
	tls_proxy_t	proxy = { .fd = -1 };

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	DEFER(tls_proxy_stop, &proxy);
	ASSERT(tls_proxy_start(&proxy, broker.port));
	for (u32 i = 0; i < (u32)ARRAY_COUNT(REMOTES); i++)
	{
		elk_t*	ctx = start_context_at(proxy.port, "", REMOTES[i], TLS_DEVICE);

		DEFER(ts_defer_destroy, &ctx);
		ASSERT_MSG(!broker_heard_from(ctx, &broker, 1500), "published to an untrusted server: %s", REMOTES[i]);
	}
}

TEST(MqttPublisherTrustsAnyServerWithVerifyOff)
{
	mqtt_broker_t	broker = { 0 };
	tls_proxy_t	proxy = { .fd = -1 };
	elk_t*		ctx;
	char		topic[160];

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	DEFER(tls_proxy_stop, &proxy);
	ASSERT(tls_proxy_start(&proxy, broker.port));
	ctx = start_context_at(proxy.port, "", "(tls (verify #f))", TLS_DEVICE);
	DEFER(ts_defer_destroy, &ctx);
	snprintf(topic, sizeof(topic), "127.0.0.1:%u/boiler/temperature", (unsigned)proxy.port);
	ASSERT(wait_publish(ctx, &broker, topic, "3.14", WAIT_MS));
}

TEST(MqttPublisherDoesNotSpeakTlsToAPlainBroker)
{
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context_at(broker.port, "", "(tls (ca-certificate \"tests/tls/ca.pem\"))", TLS_DEVICE);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_MSG(!broker_heard_from(ctx, &broker, 1500), "the broker was sent a CONNECT");
}

TEST(MqttRemoteWithTlsDefaultsToPort8883)
{
	char		error[256] = "";
	elk_t*		ctx = load("(remote \"b\" (mqtt) (tls (verify #f)))\n(device \"d\" (id (modbus 1)))",
				   error, sizeof(error), NULL);
	elk_remote_info_t info;

	ASSERT_MSG(ctx != NULL, "%s", error);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_remote_info(ctx, "b", &info), ELK_OK);
	ASSERT_EQ(info.address, "mqtt 127.0.0.1:8883");
}

TEST(MqttConfigChecksTheTlsOptionsOfARemote)
{
	static const struct { const char* text; const char* error; } CASES[] = {
		{ "(remote \"b\" (mqtt) (tls (private-key \"k.pem\")))\n(device \"d\" (id (modbus 1)))",
		  "private-key needs a certificate" },
		{ "(remote \"b\" (mqtt) (tls (cipher \"x\")))\n(device \"d\" (id (modbus 1)))",
		  "unknown option 'cipher'" },
	};
	elk_t*	ctx = NULL;
	char	error[256] = "";

	for (u32 i = 0; i < (u32)ARRAY_COUNT(CASES); i++)
	{
		test_case = CASES[i].text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, CASES[i].text, NULL), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), CASES[i].error) != NULL,
			   "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;

	/* A CA file that cannot be read is found when the remote is created. */
	ctx = load("(remote \"b\" (mqtt) (tls (ca-certificate \"tests/tls/missing.pem\")))\n(device \"d\" (id (modbus 1)))",
		   error, sizeof(error), NULL);
	ASSERT(ctx == NULL);
	ASSERT_MSG(strstr(error, "TLS settings do not load") != NULL, "got: %s", error);
}
#endif

TEST(MqttReconnectsWhenTheBrokerNeverAnswersConnect)
{
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	u64		deadline;

	broker.mute = true;
	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 3.14)\n"
			    " (access read-only)))");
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
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		text[600];
	char		error[256] = "";
	char		topic[160];

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	snprintf(text, sizeof(text),
		 "(remote \"broker\" (mqtt) (address \"127.0.0.1\") (port %u))\n"
		 "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
		 "  (point \"counter\" (id (modbus (holding 0)) (mqtt \"/counter\")) (type u16) (static 7) (access read-only)))",
		 (unsigned)broker.port);
	ctx = load(text, error, sizeof(error), NULL);
	ASSERT_MSG(ctx != NULL, "%s", error);
	DEFER(ts_defer_destroy, &ctx);

	ASSERT_MSG(wait_publish(ctx, &broker, counter_topic(&broker, topic, sizeof(topic)), "7", WAIT_MS),
		   "no publish");
}

TEST(MqttErrorFaultSuppressesThePublish)
{
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		topic[160];

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"counter\" (id (modbus (holding 0)) (mqtt \"/counter\")) (type u16) (ramp (from 0) (to 2) (step 1) (every-ms 100))\n"
			    " (access read-only)))");
	DEFER(ts_defer_destroy, &ctx);
	{
		elk_fault_t fault = { .percent = 100 };

		fault.kind = ELK_FAULT_ERROR;
		ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE("boiler"), &fault), ELK_OK);
	}

	/* The CONNACK is accepted, but every publish of the connect and the ramp is suppressed. */
	{
		u64	deadline = os_now_ms() + 600;

		while (os_now_ms() < deadline)
			(void)elk_step(ctx, 5);
	}
	ASSERT(atomic_load(&broker.connected));
	ASSERT_EQ(atomic_load(&broker.records), 0);

	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE("boiler"), ELK_FAULT_ERROR), ELK_OK);
	counter_topic(&broker, topic, sizeof(topic));
	ASSERT_MSG(wait_publish(ctx, &broker, topic, "1", WAIT_MS), "no publish after clearing the fault");
}

/* Distinct topics among the publishes recorded so far. */
static u32
distinct_topics(mqtt_broker_t* b)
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
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		device[6000];
	u32		len;
	u64		deadline;

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	len = (u32)snprintf(device, sizeof(device), "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n");
	for (u32 i = 0; i < POINTS; i++)
		len += (u32)snprintf(device + len, sizeof(device) - len,
				     "  (point \"p%u\" (id (modbus (holding %u)) (mqtt \"/p%u\")) (type u16) (static %u) (access read-only))\n",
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
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		topic[160];
	u64		deadline;
	u64		connected_at;

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (fault (kind delay) (delay-ms 300))\n"
			    "  (point \"a\" (id (modbus (holding 0)) (mqtt \"/a\")) (type u16) (static 1) (access read-only))\n"
			    "  (point \"b\" (id (modbus (holding 1)) (mqtt \"/b\")) (type u16) (static 2) (access read-only))\n"
			    "  (point \"c\" (id (modbus (holding 2)) (mqtt \"/c\")) (type u16) (static 3) (access read-only)))");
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
	mqtt_broker_t	broker = { 0 };
	elk_t*		ctx;
	char		topic[160];
	elk_point_t	pt = { .name = "pt", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 5), ELK_MQTT("/late") },
			       .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC, .value.as_u16 = 42 };

	ASSERT(mqtt_broker_start(&broker));
	DEFER(mqtt_broker_stop, &broker);
	ctx = start_context(&broker,
			    "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\"))\n"
			    "  (point \"counter\" (id (modbus (holding 0)) (mqtt \"/counter\")) (type u16) (static 7) (access read-only)))");
	DEFER(ts_defer_destroy, &ctx);
	ASSERT(wait_publish(ctx, &broker, counter_topic(&broker, topic, sizeof(topic)), "7", WAIT_MS));

	/* A point of a watched device and a whole new device, both after the first publish. */
	ASSERT_EQ(elk_device_add_point(ctx, "boiler", &pt), ELK_OK);
	ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "pump", .ids = { ELK_MODBUS_UNIT(2), ELK_MQTT("/pump") } }), ELK_OK);
	pt.ids[1] = ELK_MQTT("/speed");
	pt.value.as_u16   = 9;
	ASSERT_EQ(elk_device_add_point(ctx, "pump", &pt), ELK_OK);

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
		  "  (point \"a\" (id (modbus (holding 0)) (mqtt \"/t\")) (static 1) (access private))\n"
		  "  (point \"b\" (id (modbus (holding 1)) (mqtt \"t\")) (static 1) (access private)))",
		  "point 'b': another point of the device publishes this mqtt topic" },
		{ "(device \"x\" (id (modbus 1) (mqtt \"/a\"))\n"
		  "  (point \"p\" (id (modbus (holding 0)) (mqtt \"/b/c\")) (static 1) (access private)))\n"
		  "(device \"y\" (id (modbus 2) (mqtt \"a/b\"))\n"
		  "  (point \"q\" (id (modbus (holding 0)) (mqtt \"c\")) (static 1) (access private)))",
		  "devices 'x' and 'y' publish the same mqtt topic 'a/b/c'" },
	};
	elk_t*	ctx = NULL;

	for (u32 i = 0; i < (u32)ARRAY_COUNT(CASES); i++)
	{
		test_case = CASES[i].text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, CASES[i].text, NULL), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), CASES[i].error) != NULL,
			   "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;

	/* Two devices of one description are checked against each other. */
	ASSERT(ts_load_config(&ctx, ELK_CONFIG_TEXT, "(device \"x\" (id (modbus 1) (mqtt \"/a\"))\n"
			      "  (point \"p\" (id (modbus (holding 0)) (mqtt \"/b\")) (static 1) (access private)))\n"
			      "(device \"y\" (id (modbus 2) (mqtt \"a/\"))\n"
			      "  (point \"q\" (id (modbus (holding 0)) (mqtt \"b\")) (static 1) (access private)))", NULL) != ELK_OK);
	ASSERT_MSG(strstr(ts_load_error(), "publish the same mqtt topic 'a/b'") != NULL, "got: %s", ts_load_error());
}

TEST(MqttApiRefusesTopicsThatPublishAtOnePlace)
{
	elk_point_t	pt = { .name = "pt", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), ELK_MQTT("/t") },
			       .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC };

	/* No prefix yet: the topics of one device still may not collide. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &pt), ELK_OK);
	pt.name = "pt2";
	pt.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	pt.ids[0].address = 1;
	pt.ids[1] = ELK_MQTT("t");
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &pt), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "publishes this mqtt topic") != NULL, "got: %s", elk_last_error(ts_ctx));
	ASSERT_EQ(set_prefix("a", "/x"), ELK_OK);

	/* Another device: its point would publish at x/t once its prefix is x. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	pt.ids[1] = ELK_MQTT("/t");
	ASSERT_EQ(elk_device_add_point(ts_ctx, "b", &pt), ELK_OK);
	ASSERT_EQ(set_prefix("b", "x/"), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "same mqtt topic 'x/t'") != NULL, "got: %s", elk_last_error(ts_ctx));
	ASSERT_EQ(set_prefix("b", "/y"), ELK_OK);
	pt.name = "pt3";
	pt.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	pt.ids[0].address = 2;
	pt.ids[1] = ELK_MQTT("../t");
	ASSERT_EQ(elk_device_add_point(ts_ctx, "b", &pt), ELK_OK);
	ASSERT_EQ(set_prefix("a", "y"), ELK_ERR_INVALID);
}

TEST(MqttRemoteIsNoModbusTarget)
{
	static const char* const DEVICES[] = {
		"(device \"g\" (id (modbus 1)) (gateway \"broker\"))",
		"(device \"d\" (id (modbus 1))\n"
		"  (point \"p\" (id (modbus (holding 0))) (static 1) (on-read (remote-write \"broker\" (holding 0) 1)) (access private)))",
		"(device \"d\" (id (modbus 1))\n"
		"  (point \"p\" (id (modbus (holding 0))) (static 1) (on-read (remote-read \"broker\" (holding 0) (into self))) (access private)))",
	};
	elk_t*		ctx = NULL;
	char		text[600];

	for (u32 i = 0; i < (u32)ARRAY_COUNT(DEVICES); i++)
	{
		snprintf(text, sizeof(text), "(remote \"broker\" (mqtt))\n%s", DEVICES[i]);
		test_case = text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, text, NULL), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), "mqtt publisher") != NULL, "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;

	/* The same remote in a context, and the C calls. */
	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_TEXT, "(remote \"broker\" (mqtt))\n(device \"d\" (id (modbus 1)))", NULL), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "g", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_gateway(ctx, "g", &(elk_modbus_gateway_t){ .remote = "broker", .unit = 0 }), ELK_ERR_INVALID);
	ASSERT_EQ(ts_remote_write16(ctx, "broker", 1, ELK_MODBUS_HOLDING, 0, 1), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ctx), "mqtt publisher") != NULL, "got: %s", elk_last_error(ctx));
}

TEST(MqttConfigRejectsModbusClientOptions)
{
	static const struct { const char* text; const char* error; } CASES[] = {
		{ "(remote \"b\" (mqtt) (unit-id 1))\n(device \"d\" (id (modbus 1)))",
		  "unit-id is not valid for the mqtt transport" },
		{ "(remote \"b\" (mqtt) (timeout-ms 500))\n(device \"d\" (id (modbus 1)))",
		  "timeout-ms is not valid for the mqtt transport" },
		{ "(remote \"b\" (mqtt) (address \"broker.example\"))\n(device \"d\" (id (modbus 1)))",
		  "must be an IP address" },
		{ "(remote \"b\" (mqtt (password \"x\")))\n(device \"d\" (id (modbus 1)))",
		  "password needs a user name" },
		{ "(remote \"b\" (mqtt (username \"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\")))\n(device \"d\" (id (modbus 1)))",
		  "at most 127 bytes" },
		{ "(remote \"m\" (port 502) (username \"u\"))\n(device \"d\" (id (modbus 1)))",
		  "unknown option 'username'" },
		{ "(remote \"m\" (port 502) (retain #t))\n(device \"d\" (id (modbus 1)))",
		  "unknown option 'retain'" },
		{ "(endpoint \"ep\" (mqtt))\n(device \"d\" (id (modbus 1)))",
		  "mqtt" },
	};
	elk_t*	ctx = NULL;

	for (u32 i = 0; i < (u32)ARRAY_COUNT(CASES); i++)
	{
		test_case = CASES[i].text;
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		ASSERT_EQ(elk_load_config(ctx, ELK_CONFIG_TEXT, CASES[i].text, NULL), ELK_ERR_CONFIG);
		ASSERT_MSG(strstr(elk_last_error(ctx), CASES[i].error) != NULL,
			   "got: %s", elk_last_error(ctx));
		elk_destroy(ctx);
		ctx = NULL;
	}
	test_case = NULL;
}
