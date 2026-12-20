/* An elk endpoint with MQTT framing is a broker for the MQTT points of its devices: the elk MQTT client
 * and the Modbus client against one context that a thread steps, with the device served by both at once. */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#include "elk.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

typedef struct
{
	elk_t*		ctx;
	pthread_t	thread;
	_Atomic bool	stop;
	bool		running;
} stepper_t;

static void*
step_main(void* arg)
{
	stepper_t*	s = arg;

	while (!atomic_load(&s->stop))
		(void)elk_step(s->ctx, 20);
	return NULL;
}

static void
stepper_stop(void* arg)
{
	stepper_t*	s = arg;

	if (!s->running)
		return;
	atomic_store(&s->stop, true);
	pthread_join(s->thread, NULL);
	s->running = false;
}

static void
stepper_start(stepper_t* s, elk_t* ctx)
{
	memset(s, 0, sizeof(*s));
	s->ctx     = ctx;
	s->running = pthread_create(&s->thread, NULL, step_main, s) == 0;
	ASSERT(s->running);
}

typedef struct
{
	u16	mqtt_port;
	u16	mbap_port;
	u16	http_port;
} ports_t;

/* A device "boiler" (unit 1, prefix /boiler) with a mapped f32, an MQTT-only u16 and a mapped u16; one MBAP
 * endpoint "modbus" and one MQTT endpoint "broker" that both serve it. */
static void
make_world(elk_t* ctx, ports_t* ports, const char* user, const char* pass)
{
	elk_point_t	temperature = { .name = "temperature", .type = ELK_TYPE_F32, .kind = ELK_POINT_STATIC,
					.ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), ELK_MQTT("/temperature") },
					.value = { .as_f32 = 21.5f } };
	elk_point_t	setpoint = { .name = "setpoint", .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC,
				     .ids = { ELK_MQTT("/setpoint") }, .value = { .as_u16 = 7 } };
	elk_point_t	count = { .name = "count", .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC,
				  .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), ELK_MQTT("/count") }, .value = { .as_u16 = 3 } };
	elk_endpoint_t	modbus = { .name = "modbus" };
	elk_endpoint_t	broker = { .name = "broker", .framing = ELK_FRAMING_MQTT, .http_address = "127.0.0.1" };

	ports->mqtt_port = ts_free_port();
	ports->mbap_port = ts_free_port();
	ports->http_port = ts_free_port();
	modbus.link.tcp.port  = ports->mbap_port;
	broker.link.tcp.port  = ports->mqtt_port;
	broker.http_port      = ports->http_port;
	broker.mqtt.username  = user;
	broker.mqtt.password  = pass;
	ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "boiler", .ids = { ELK_MODBUS_UNIT(1), ELK_MQTT("/boiler") } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, "boiler", &temperature), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, "boiler", &setpoint), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ctx, "boiler", &count), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, "boiler", "modbus"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, "boiler", "broker"), ELK_OK);
	ASSERT_MSG(elk_add_endpoint(ctx, &modbus) == ELK_OK, "%s", elk_last_error(ctx));
	ASSERT_MSG(elk_add_endpoint(ctx, &broker) == ELK_OK, "%s", elk_last_error(ctx));
}

static elk_client_t*
mqtt_client(u16 port, const char* user, const char* pass)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*		c = NULL;

	o.link.kind      = ELK_LINK_TCP;
	o.framing        = ELK_FRAMING_MQTT;
	o.link.tcp.port  = port;
	o.timeout_ms     = 3000;
	o.mqtt.username  = user;
	o.mqtt.password  = pass;
	(void)elk_client_open(&o, &c);
	return c;
}

static elk_client_t*
modbus_client(u16 port)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*		c = NULL;

	o.link.tcp.port = port;
	o.timeout_ms    = 3000;
	ASSERT_EQ(elk_client_open(&o, &c), ELK_OK);
	return c;
}

static elk_target_t
topic(const char* text, elk_value_type_t type)
{
	return (elk_target_t){ .ids[1] = ELK_MQTT(text), .type = type };
}

/* The value of a point of the device, or -1 when it cannot be read. */
static double
device_number(elk_t* ctx, const char* point)
{
	elk_value_t	v = { 0 };

	if (elk_device_read(ctx, "boiler", point, &v) != ELK_OK)
		return -1;
	switch (v.type)
	{
		case ELK_TYPE_U16:	return v.value.as_u16;
		case ELK_TYPE_F32:	return v.value.as_f32;
		default:		return -1;
	}
}

/* Waits until the point has the value (a publish is not acknowledged to the client), up to 2 s. */
static bool
becomes(elk_t* ctx, const char* point, double want)
{
	for (u32 i = 0; i < 200; i++)
	{
		if (device_number(ctx, point) == want)
			return true;
		usleep(10 * 1000);
	}
	return false;
}

TEST(MqttEndpointServesTheMqttPointsOfItsDevicesToTheElkClient)
{
	ports_t		ports;
	stepper_t	stepper = { 0 };
	elk_client_t*	c = NULL;
	elk_value_t	v;
	elk_target_t	t;

	make_world(ts_ctx, &ports, NULL, NULL);
	DEFER(stepper_stop, &stepper);
	DEFER(ts_defer_client_close, &c);
	stepper_start(&stepper, ts_ctx);
	c = mqtt_client(ports.mqtt_port, NULL, NULL);
	ASSERT(c != NULL);
	t = topic("boiler/temperature", ELK_TYPE_F32);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);		/* the retained value: the current one */
	ASSERT_EQ(v.value.as_f32, 21.5f);
	t = topic("boiler/setpoint", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 7);
	t = topic("boiler/nothing", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_ERR_NO_VALUE);	/* no such point: nothing retained */
	/* a write is a publish at the topic of the point */
	t = topic("boiler/setpoint", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(c, &t, &ELK_U16(9)), ELK_OK);
	ASSERT(becomes(ts_ctx, "setpoint", 9));
	/* the host sees what the point is; a later read gives the new value */
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 9);
}

TEST(MqttEndpointAndModbusEndpointShareOneDeviceBothWays)
{
	ports_t		ports;
	stepper_t	stepper = { 0 };
	elk_client_t*	mqtt = NULL;
	elk_client_t*	modbus = NULL;
	elk_mailbox_t*	mb = NULL;
	elk_message_t	m;
	uint16_t	word = 0;
	elk_target_t	t;

	make_world(ts_ctx, &ports, NULL, NULL);
	DEFER(stepper_stop, &stepper);
	DEFER(ts_defer_client_close, &mqtt);
	DEFER(ts_defer_client_close, &modbus);
	DEFER(ts_defer_mailbox_destroy, &mb);
	stepper_start(&stepper, ts_ctx);
	mqtt   = mqtt_client(ports.mqtt_port, NULL, NULL);
	modbus = modbus_client(ports.mbap_port);
	ASSERT(mqtt != NULL);
	ASSERT_EQ(elk_mailbox_create(&mb), ELK_OK);
	t = topic("boiler/count", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_subscribe(mqtt, &t, mb), ELK_OK);
	ASSERT_EQ(elk_mailbox_receive(mb, 3000, &m), ELK_OK);	/* the retained value */
	ASSERT_EQ(m.value.value.as_u16, 3);
	/* a Modbus write is seen by the MQTT subscriber */
	ASSERT_EQ(ts_write_register(modbus, 1, 10, 55), ELK_OK);
	ASSERT_EQ(elk_mailbox_receive(mb, 3000, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 55);
	/* an MQTT write is read back over Modbus, and is shown to the subscriber as well */
	ASSERT_EQ(elk_client_write(mqtt, &t, &ELK_U16(77)), ELK_OK);
	ASSERT(becomes(ts_ctx, "count", 77));
	ASSERT_EQ(ts_read_holding_registers(modbus, 1, 10, 1, &word), ELK_OK);
	ASSERT_EQ(word, 77);
	ASSERT_EQ(elk_mailbox_receive(mb, 3000, &m), ELK_OK);
	ASSERT_EQ(m.value.value.as_u16, 77);
	/* an MQTT write to a read-only point is refused like a Modbus one would be */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "boiler", &(elk_point_t){ .name = "locked", .type = ELK_TYPE_U16, .kind = ELK_POINT_STATIC,
					.ids = { ELK_MQTT("/locked") }, .value = { .as_u16 = 1 }, .access = ELK_POINT_READ_ONLY }), ELK_OK);
	t = topic("boiler/locked", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(mqtt, &t, &ELK_U16(2)), ELK_OK);	/* acknowledged by the broker (QoS 0: nothing to say) */
	usleep(200 * 1000);
	ASSERT_EQ(device_number(ts_ctx, "locked"), 1);
}

TEST(MqttEndpointAsksForItsLogin)
{
	ports_t		ports;
	stepper_t	stepper = { 0 };
	elk_client_t*	anonymous = NULL;
	elk_client_t*	wrong = NULL;
	elk_client_t*	right = NULL;
	elk_value_t	v;
	elk_target_t	t = topic("boiler/setpoint", ELK_TYPE_U16);

	make_world(ts_ctx, &ports, "operator", "s3cret");
	DEFER(stepper_stop, &stepper);
	DEFER(ts_defer_client_close, &anonymous);
	DEFER(ts_defer_client_close, &wrong);
	DEFER(ts_defer_client_close, &right);
	stepper_start(&stepper, ts_ctx);
	anonymous = mqtt_client(ports.mqtt_port, NULL, NULL);
	ASSERT(anonymous == NULL || elk_client_read(anonymous, &t, &v) != ELK_OK);
	wrong = mqtt_client(ports.mqtt_port, "operator", "nope");
	ASSERT(wrong == NULL || elk_client_read(wrong, &t, &v) != ELK_OK);
	right = mqtt_client(ports.mqtt_port, "operator", "s3cret");
	ASSERT(right != NULL);
	ASSERT_EQ(elk_client_read(right, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 7);
}

TEST(MqttEndpointOptionsRoundTripAndRefuseWhatDoesNotFit)
{
	ports_t		ports;
	elk_endpoint_t	got = { 0 };
	elk_endpoint_t	o = { .name = "extra", .framing = ELK_FRAMING_MQTT };

	make_world(ts_ctx, &ports, "operator", "s3cret");
	ASSERT_EQ(elk_get_endpoint_options(ts_ctx, "broker", &got), ELK_OK);
	ASSERT_EQ(got.framing, ELK_FRAMING_MQTT);
	ASSERT_EQ(got.link.kind, ELK_LINK_TCP);
	ASSERT_EQ(got.link.tcp.port, ports.mqtt_port);
	ASSERT_EQ(got.mqtt.username, "operator");
	ASSERT_EQ(got.mqtt.password, "s3cret");
	ASSERT_EQ(got.mqtt.client_id, NULL);
	/* the options of a client or a Modbus endpoint do not fit a broker */
	o.link.tcp.port = ts_free_port();
	o.mqtt.client_id = "me";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "client_id") != NULL);
	o.mqtt.client_id = NULL;
	o.mqtt.retain = true;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	o.mqtt.retain = false;
	o.mqtt.password = "no user name";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	o.mqtt.password = NULL;
	o.modbus.broadcast_execute = true;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	o.modbus.broadcast_execute = false;
	o.link.kind = ELK_LINK_UDP;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);	/* MQTT runs on TCP */
	o.link.kind = ELK_LINK_TCP;
	/* mqtt.* on a Modbus endpoint */
	o.framing = ELK_FRAMING_MODBUS_MBAP;
	o.mqtt.username = "u";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	/* a device without an MQTT prefix cannot be served by a broker, and the check says so */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "plain", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "plain", "broker"), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "no MQTT prefix") != NULL);
	/* a device with a prefix and no unit id is served by a broker, and by no Modbus endpoint */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "sensor", .ids = { ELK_MQTT("/sensor") } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "sensor", "broker"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "sensor", "modbus"), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "no unit id") != NULL);
	/* two devices with one unit id are fine on a broker, as long as no Modbus endpoint serves both */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "twin", .ids = { ELK_MODBUS_UNIT(1), ELK_MQTT("/twin") } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "twin", "broker"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "twin", "modbus"), ELK_ERR_INVALID);	/* unit 1 is boiler's there */
}

TEST(MqttEndpointRestartsReportsItsHealthAndHonoursLinkFaults)
{
	ports_t		ports;
	stepper_t	stepper = { 0 };
	elk_client_t*	c = NULL;
	elk_client_t*	again = NULL;
	elk_health_t	health;
	elk_value_t	v;
	elk_target_t	t = topic("boiler/setpoint", ELK_TYPE_U16);
	elk_fault_t	delay = { .kind = ELK_FAULT_DELAY, .delay_ms = 300, .percent = 100 };
	u64		start;

	make_world(ts_ctx, &ports, NULL, NULL);
	DEFER(stepper_stop, &stepper);
	DEFER(ts_defer_client_close, &c);
	DEFER(ts_defer_client_close, &again);
	stepper_start(&stepper, ts_ctx);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_ENDPOINT, "broker", &health), ELK_OK);
	ASSERT_EQ(health.state, ELK_STATE_UP);
	c = mqtt_client(ports.mqtt_port, NULL, NULL);
	ASSERT(c != NULL);
	ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	/* a restart drops the clients and serves again on the same port (the thread that waits on the listeners
	 * is stopped first: a socket another thread is polling is not released by closing it) */
	stepper_stop(&stepper);
	ASSERT_EQ(elk_endpoint_restart(ts_ctx, "broker", NULL), ELK_OK);
	stepper_start(&stepper, ts_ctx);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_ENDPOINT, "broker", &health), ELK_OK);
	ASSERT_EQ(health.state, ELK_STATE_UP);
	ASSERT(health.changes >= 2);
	again = mqtt_client(ports.mqtt_port, NULL, NULL);
	ASSERT(again != NULL);
	ASSERT_EQ(elk_client_read(again, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 7);
	/* an endpoint delay fault holds every packet of the broker back */
	ASSERT_EQ(elk_set_fault(ts_ctx, &(elk_fault_owner_t){ ELK_OBJECT_ENDPOINT, "broker" }, &delay), ELK_OK);
	start = os_now_ms();
	ASSERT_EQ(elk_client_read(again, &t, &v), ELK_OK);
	ASSERT(os_now_ms() - start >= 280);
	/* the broker stops with the endpoint */
	ASSERT_EQ(elk_stop_endpoint(ts_ctx, "broker"), ELK_OK);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_ENDPOINT, "broker", &health), ELK_OK);
	ASSERT_EQ(health.state, ELK_STATE_STOPPED);
}

/* The body of GET /metrics of the broker's HTTP endpoint. */
static bool
fetch_metrics(u16 port, char* out, size_t cap)
{
	int		fd = ts_connect_loopback(port, AF_INET, 2000);
	static const char request[] = "GET /metrics HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n";
	size_t		len = 0;

	if (fd < 0 ||
	    !ts_send_socket(fd, (const u8*)request, sizeof(request) - 1))
		return false;
	for (;;)
	{
		ssize_t	got = recv(fd, out + len, cap - len - 1, 0);

		if (got <= 0)
			break;
		len += (size_t)got;
	}
	out[len] = '\0';
	close(fd);
	return len > 0;
}

TEST(MqttEndpointShowsItsMetrics)
{
	ports_t		ports;
	stepper_t	stepper = { 0 };
	elk_client_t*	c = NULL;
	static char	text[32768];
	elk_target_t	t = topic("boiler/setpoint", ELK_TYPE_U16);

	make_world(ts_ctx, &ports, NULL, NULL);
	DEFER(stepper_stop, &stepper);
	DEFER(ts_defer_client_close, &c);
	stepper_start(&stepper, ts_ctx);
	c = mqtt_client(ports.mqtt_port, NULL, NULL);
	ASSERT(c != NULL);
	ASSERT_EQ(elk_client_write(c, &t, &ELK_U16(12)), ELK_OK);
	ASSERT(becomes(ts_ctx, "setpoint", 12));
	t = topic("boiler/temperature", ELK_TYPE_F32);
	{
		elk_value_t	v;

		ASSERT_EQ(elk_client_read(c, &t, &v), ELK_OK);
	}
	ASSERT(fetch_metrics(ports.http_port, text, sizeof(text)));
	ASSERT(strstr(text, "framing=\"mqtt\"") != NULL);
	ASSERT(strstr(text, "elk_mqtt_sessions 1") != NULL);
	ASSERT(strstr(text, "elk_mqtt_writes_total{result=\"ok\"} 1") != NULL);
	ASSERT(strstr(text, "elk_mqtt_packets_total{type=\"connect\",direction=\"received\"} 1") != NULL);
	ASSERT(strstr(text, "elk_mqtt_packets_total{type=\"connack\",direction=\"sent\"} 1") != NULL);
	ASSERT(strstr(text, "elk_mqtt_publishes_total{direction=\"received\"} 1") != NULL);
	ASSERT(strstr(text, "elk_mqtt_suppressed_total{reason=\"publish\"} 0") != NULL);
	ASSERT(strstr(text, "elk_requests_total") == NULL);		/* no Modbus counters on a broker */
}
