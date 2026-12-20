/* The real binary with an (endpoint ... (mqtt)) form: a broker that clients read and write, one device served over
 * Modbus and MQTT at once, and `--health` of an MQTT endpoint. */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#include "elk.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include <arpa/inet.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct
{
	ts_server_t	server;
	u16		mqtt_port;
	u16		modbus_port;
	char		config[1024];
} cli_server_t;

static void
cli_server_stop(void* arg)
{
	cli_server_t*	s = arg;

	ts_server_cleanup(&s->server);
}

/* Starts `elk` on a config with a Modbus endpoint, a broker with `login` in its (mqtt ...) form, and one device. */
static bool
start(cli_server_t* s, const char* login)
{
	const char*	bin = getenv("ELK_BIN");
	char*		argv[] = { (char*)(bin ? bin : "./elk"), NULL, NULL };
	char		text[1024];

	memset(s, 0, sizeof(*s));
	s->server = (ts_server_t){ .pid = -1, .master_fd = -1, .probe_family = AF_INET,
				   .flags = TS_CAPTURE_STDERR | TS_NULL_STDOUT | TS_CLEAN_EXIT,
				   .label = "mqtt serve", .ready_needle = "mqtt broker listening on" };
	s->mqtt_port   = ts_free_port();
	s->modbus_port = ts_free_port();
	s->server.probe_port = s->mqtt_port;
	snprintf(text, sizeof(text),
		 "(endpoint \"plant\" (address \"127.0.0.1\") (port %u))\n"
		 "(endpoint \"broker\" (address \"127.0.0.1\") (port %u) (mqtt %s))\n"
		 "(device \"boiler\" (id (modbus 1) (mqtt \"/boiler\")) (endpoints \"plant\" \"broker\")\n"
		 "  (point \"temperature\" (id (modbus (holding 0)) (mqtt \"/temperature\")) (type float32) (static 21.5))\n"
		 "  (point \"setpoint\" (id (modbus (holding 2)) (mqtt \"/setpoint\")) (static 60))\n"
		 "  (point \"running\" (id (mqtt \"/running\")) (type bool) (static on)))\n",
		 s->modbus_port, s->mqtt_port, login);
	if (!ts_write_config(&s->server, "/tmp/elk-mqtt-serve-XXXXXX", text))
		return false;
	snprintf(s->config, sizeof(s->config), "%s", s->server.config);
	argv[1] = s->server.config;
	return ts_server_start(&s->server, argv);
}

static elk_client_t*
mqtt_client(u16 port, const char* user, const char* pass)
{
	elk_client_options_t	o = { .framing = ELK_FRAMING_MQTT, .timeout_ms = 3000 };
	elk_client_t*		c = NULL;

	o.link.tcp.port = port;
	o.mqtt.username = user;
	o.mqtt.password = pass;
	(void)elk_client_open(&o, &c);
	return c;
}

static elk_target_t
topic(const char* text, elk_value_type_t type)
{
	return (elk_target_t){ .ids[0] = ELK_MQTT(text), .type = type };
}

TEST(MqttEndpointOfTheBinaryServesAClientAndModbusAtOnce)
{
	cli_server_t	s;
	elk_client_t*	mqtt = NULL;
	elk_client_t*	modbus = NULL;
	elk_value_t	v;
	elk_target_t	t;
	uint16_t	word = 0;
	elk_client_options_t	o = { .timeout_ms = 3000 };

	DEFER(cli_server_stop, &s);
	DEFER(ts_defer_client_close, &mqtt);
	DEFER(ts_defer_client_close, &modbus);
	ASSERT(start(&s, ""));
	mqtt = mqtt_client(s.mqtt_port, NULL, NULL);
	ASSERT(mqtt != NULL);
	t = topic("boiler/temperature", ELK_TYPE_F32);
	ASSERT_EQ(elk_client_read(mqtt, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_f32, 21.5f);
	t = topic("boiler/running", ELK_TYPE_BOOL);
	ASSERT_EQ(elk_client_read(mqtt, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_bool, true);
	/* a write over MQTT is read over Modbus */
	t = topic("boiler/setpoint", ELK_TYPE_U16);
	ASSERT_EQ(elk_client_write(mqtt, &t, &ELK_U16(75)), ELK_OK);
	o.link.tcp.port = s.modbus_port;
	ASSERT_EQ(elk_client_open(&o, &modbus), ELK_OK);
	for (u32 i = 0; i < 200 && word != 75; i++)
	{
		ASSERT_EQ(ts_read_holding_registers(modbus, 1, 2, 1, &word), ELK_OK);
		if (word != 75)
			usleep(10 * 1000);
	}
	ASSERT_EQ(word, 75);
	/* and the other way round */
	ASSERT_EQ(ts_write_register(modbus, 1, 2, 80), ELK_OK);
	ASSERT_EQ(elk_client_read(mqtt, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 80);
}

TEST(MqttEndpointOfTheBinaryAsksForItsLoginAndHealthUsesIt)
{
	cli_server_t	s;
	elk_client_t*	bad = NULL;
	elk_client_t*	good = NULL;
	elk_value_t	v;
	elk_target_t	t = topic("boiler/setpoint", ELK_TYPE_U16);
	char		out[1024];
	const char*	bin = getenv("ELK_BIN");
	char*		health[] = { (char*)(bin ? bin : "./elk"), "--health", "--endpoint", "broker", NULL, NULL };

	DEFER(cli_server_stop, &s);
	DEFER(ts_defer_client_close, &bad);
	DEFER(ts_defer_client_close, &good);
	ASSERT(start(&s, "(username \"operator\") (password \"s3cret\")"));
	bad = mqtt_client(s.mqtt_port, "operator", "nope");
	ASSERT(bad == NULL || elk_client_read(bad, &t, &v) != ELK_OK);
	good = mqtt_client(s.mqtt_port, "operator", "s3cret");
	ASSERT(good != NULL);
	ASSERT_EQ(elk_client_read(good, &t, &v), ELK_OK);
	ASSERT_EQ(v.value.as_u16, 60);
	/* --health connects with that login and says the broker is up; once it is down, it says so */
	health[4] = s.server.config;
	ASSERT_EQ(ts_exec(health, NULL, out, sizeof(out)), 0);
	ASSERT(ts_server_stop(&s.server));
	ASSERT_EQ(ts_exec(health, NULL, out, sizeof(out)), 1);
}
