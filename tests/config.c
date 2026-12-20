#include "vtest.h"
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_case.h"
#include "build_config.h"
#include "elk.h"
#include "config/config.h"
#include "config/config_device.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "device/machine.h"
#include "vlib/macros.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#ifndef _WIN32
#include <sys/socket.h>
#endif

TS_CONTEXT_PER_TEST(ts_ctx)

#define EXPECT_ERROR(text, fragment)							\
	do {										\
		config_t	c = { 0 };						\
		char		e[1024] = "";						\
		ASSERT_FAILURE(ts_load_config_text((text), &c, e, sizeof(e)));			\
		ASSERT_EQ(strstr(e, (fragment)) != NULL);				\
	} while (0)

#define DEV " (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))"

/* Loads `text`, printing the error and failing the test when it does not load. */
static ts_loaded_t
load_ok(const char* text)
{
	ts_loaded_t	loaded;
	char		e[512] = "";
	bool		ok = ts_load_devices(text, &loaded, e, sizeof(e));

	ASSERT_MSG(ok, "config failed to load: %s -- got: %s", text, e);
	return loaded;
}

/* The same for the settings that stay in the config (endpoints, remotes, lines). */
static config_t
load_config_ok(const char* text)
{
	config_t	c = { 0 };
	char		e[512] = "";
	bool		ok = ts_load_config_text(text, &c, e, sizeof(e));

	ASSERT_MSG(ok, "config failed to load: %s -- got: %s", text, e);
	return c;
}

/* One config text and the error fragment it must fail with (NULL: it must load). */
struct cfg_case {
	const char*	text;
	const char*	error;
};

/* Runs the rows; when `mode` is set every '@' in a row's text and error is replaced by it. */
static void
run_mode_cases(const char* mode, const struct cfg_case* cases, u32 count)
{
	for (u32 i = 0; i < count; i++)
	{
		config_t	c = { 0 };
		char		text[2048];
		char		error[256];
		char		e[512] = "";
		const char*	row[2] = { cases[i].text, cases[i].error };
		char*		dst[2] = { text, error };
		bool		ok;
		bool		pass;

		for (u32 k = 0; k < 2; k++)
		{
			u32	n = 0;

			for (const char* t = row[k]; t && *t && n + 1 < (k ? 256u : 2048u); t++)
			{
				if (k == 0 && mode && strncmp(t, "(transport @)", 13) == 0)
				{
					for (const char* f = ts_transport_forms(mode); *f; f++)
						dst[k][n++] = *f;
					t += 12;
					continue;
				}
				if (*t != '@' || !mode)
					dst[k][n++] = *t;
				else
					for (const char* m = mode; *m; m++)
						dst[k][n++] = *m;
			}
			if (row[k])
				dst[k][n] = '\0';
		}
		ok = ts_load_config_text(text, &c, e, sizeof(e));
		pass = cases[i].error ? !ok && strstr(e, error) != NULL : ok;
		ASSERT_MSG(pass, "config case failed (expected %s): %s\n  got: %s",
			  cases[i].error ? error : "to load", text, e);
	}
}

static void
run_cases(const struct cfg_case* cases, u32 count)
{
	run_mode_cases(NULL, cases, count);
}

/* Builds head + count copies of item (each '@' becomes the copy's index) + tail into buf. */
static const char*
gen_text(char* buf, u32 size, const char* head, const char* item, u32 count, const char* tail)
{
	u32	n = (u32)snprintf(buf, size, "%s", head);

	for (u32 i = 0; i < count; i++)
	{
		for (const char* t = item; *t && n + 16 < size; t++)
		{
			if (*t == '@')
				n += (u32)snprintf(buf + n, size - n, "%u", i);
			else
				buf[n++] = *t;
		}
	}
	snprintf(buf + n, size - n, "%s", tail);
	return buf;
}

static const struct {
	const char*	name;
	transport_t	transport;
	const char*	path_option;
} SERVER_MODES[] = {
	{ "tcp",          XPORT_TCP,          "" },
	{ "rtu-pty",      XPORT_RTU_PTY,      "" },
	{ "rtu-device",   XPORT_RTU_DEVICE,   " (path \"/dev/ttyS0\")" },
	{ "rtu-tcp",      XPORT_RTU_TCP,      "" },
	{ "ascii-pty",    XPORT_ASCII_PTY,    "" },
	{ "ascii-device", XPORT_ASCII_DEVICE, " (path \"/dev/ttyS0\")" },
	{ "ascii-tcp",    XPORT_ASCII_TCP,    "" },
};

TEST(ConfigSourceIsCheckedAndNullIsRefused)
{
	ASSERT_EQ(elk_load_config(ts_ctx, (elk_config_source_t)99, "(device \"d\")", NULL), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "unknown config source") != NULL, "%s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, NULL, NULL), ELK_ERR_CONFIG);
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_TEXT, NULL, NULL) != ELK_OK);
}

TEST(ConfigLoadsServerAndDevice)
{
	config_t	config = { 0 };
	char		err[256] = "";
	u16		out[2] = { 0, 0 };

	ASSERT_SUCCESS(ts_load_config_text(
		"; a comment\n(endpoint \"ep\" (port 1600) (address \"127.0.0.1\") (seed 5))\n(device \"test\" (id (modbus 4)) (point \"holding-0\" (id (modbus (holding 0))) (static 42)) (point \"input-0\" (id (modbus (input 0))) (type float32) (static 1.0)) (point \"coil-3\" (id (modbus (coil 3))) (static on)))\n", &config, err, sizeof(err)));
	ts_loaded_t	loaded;
	ASSERT_SUCCESS(ts_load_devices(
		"; a comment\n(endpoint \"ep\" (port 1600) (address \"127.0.0.1\") (seed 5))\n(device \"test\" (id (modbus 4)) (point \"holding-0\" (id (modbus (holding 0))) (static 42)) (point \"input-0\" (id (modbus (input 0))) (type float32) (static 1.0)) (point \"coil-3\" (id (modbus (coil 3))) (static on)))\n", &loaded, err, sizeof(err)));

	ASSERT_EQ(config.endpoints[0].options.link.tcp.port == 1600 && config.endpoints[0].options.seed == 5);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.address, "127.0.0.1");
	ASSERT_EQ(loaded.device_count, 1);
	ASSERT_EQ(loaded.devices[0]->unit_id == 4 && strcmp(loaded.devices[0]->name, "test") == 0);
	ASSERT_SUCCESS(device_read(loaded.devices[0], SPACE_HOLDING, 0, 1, out));
	ASSERT_EQ(out[0], 42);
	ASSERT_SUCCESS(device_read(loaded.devices[0], SPACE_INPUT, 0, 2, out));
	ASSERT_EQ(out[0] == 0x3F80 && out[1] == 0);
	ASSERT_SUCCESS(device_read(loaded.devices[0], SPACE_COIL, 3, 1, out));
	ASSERT_EQ(out[0], 1);
}

TEST(ConfigCountExpandsConsecutiveAddresses)
{
	ts_loaded_t	config = { 0 };
	u16		out[16];

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (count 16) (static on)) (point \"holding-10\" (id (modbus (holding 10))) (type u32) (count 2) (static 7)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_COIL, 0, 16, out));
	ASSERT_EQ(out[15], 1);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 10, 4, out));
	ASSERT_EQ(out[1] == 7 && out[3] == 7);
	ASSERT_FAILURE(device_read(config.devices[0], SPACE_HOLDING, 14, 1, out));
}

TEST(ConfigTypeBoolMakesAnUnmappedPointAFlag)
{
	ts_loaded_t	config = { 0 };
	elk_point_t	point;

	static const struct cfg_case cases[] = {
		{ "(device \"d\" (point \"a\" (id (modbus (holding 0))) (type bool) (access private)))", "not for registers" },
		{ "(device \"d\" (point \"a\" (id (modbus (input 0))) (type bool) (access write-only)))", "not for registers" },
		{ "(device \"d\" (point \"a\" (id (modbus (coil 0))) (type u16) (access private)))", "or write (type bool)" },
		{ "(device \"d\" (point \"a\" (type bool) (ramp (from 0) (to 1) (step 1) (every-ms 100))))", "can only be (static on/off)" },
		{ "(device \"d\" (point \"a\" (type bool) (noise (amplitude 1))))", "cannot have (noise" },
	};
	run_cases(cases, ARRAY_COUNT(cases));

	config = load_ok("(device \"d\" (point \"flag\" (type bool) (static on)) (point \"off\" (type bool))"
			 " (point \"alarm\" (id (modbus (discrete 0))) (type bool)))");
	ASSERT(ts_point_at(config.devices[0]->owner, config.devices[0]->name, 0, &point));
	ASSERT_EQ(point.type, ELK_TYPE_BOOL);
	ASSERT_EQ(point.ids[0].protocol, ELK_PROTOCOL_NONE);
	ASSERT_EQ(point.value.as_bool, false);	/* point_at leaves the value to elk_device_read() */
	ASSERT(ts_point_at(config.devices[0]->owner, config.devices[0]->name, 2, &point));
	ASSERT_EQ(point.ids[0].protocol, ELK_PROTOCOL_MODBUS);
	ASSERT_EQ(point.ids[0].space, ELK_MODBUS_DISCRETE);
}

TEST(ConfigPointNoteIsKeptForEveryPointOfACount)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (note \"device\") (point \"holding-0\" (id (modbus (holding 0))) (count 3) (static 1) (note \"Flow\")) (point \"holding-10\" (id (modbus (holding 10))) (static 1)))");
	dev = config.devices[0];
	ASSERT_EQ(dev->point_count, 4);
	ASSERT_EQ(strcmp(dev->points[0].note, "Flow") == 0 && strcmp(dev->points[1].note, "Flow") == 0 &&
		  strcmp(dev->points[2].note, "Flow") == 0);
	ASSERT_EQ(dev->points[3].note, NULL);
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 1) (note \"01234567890123456789012345678901234567890123456789012345678901230123456789012345678901234567890123456789012345678901234567890123\")))",
		     "note is longer than 127 bytes");

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"flow\" (id (modbus (holding 0))) (type float32) (count 2) (unit \"m3/h\") (access read-only)) (point \"mode\" (id (modbus (holding 10))) (static 1) (access read-only)))");
	dev = config.devices[0];
	ASSERT_EQ(strcmp(dev->points[0].unit, "m3/h"), 0);
	ASSERT_EQ(strcmp(dev->points[1].unit, "m3/h"), 0);
	ASSERT(dev->points[2].unit == NULL);
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"flow\" (id (modbus (holding 0))) (unit \"0123456789abcdef\") (access read-only)))",
		     "unit is longer than 15 bytes");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"flag\" (id (modbus (coil 0))) (unit \"bar\") (access read-only)))",
		     "needs a numeric point");

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"level\" (id (modbus (holding 0))) (type s16) (static 37) (range (min -10) (max 90)) (access read-only)) (point \"flow\" (id (modbus (holding 2))) (type float32) (static 2.25) (range (min -1.5) (max 8.5)) (access read-only)) (point \"free\" (id (modbus (holding 4))) (static 5) (access read-only)))");
	dev = config.devices[0];
	ASSERT(dev->points[0].has_range);
	ASSERT_EQ(dev->points[0].range_min, -10.0);
	ASSERT_EQ(dev->points[0].range_max, 90.0);
	ASSERT_EQ(dev->points[0].static_value, 37.0);
	ASSERT_EQ(dev->points[1].range_min, -1.5);
	ASSERT_EQ(dev->points[1].static_value, 2.25);
	ASSERT(!dev->points[2].has_range);
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"level\" (id (modbus (holding 0))) (static 95) (range (min 0) (max 90)) (access read-only)))",
		     "start value is outside the range");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"level\" (id (modbus (holding 0))) (range (min 9) (max 3)) (access read-only)))",
		     "min <= max");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"level\" (id (modbus (holding 0))) (range (min 9)) (access read-only)))",
		     "max");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"flag\" (id (modbus (coil 0))) (range (min 0) (max 1)) (access read-only)))",
		     "needs a numeric point");
}

TEST(ConfigParsesPointIds)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1) (mqtt \"/dev\"))"
					 " (point \"none\" (id))"
					 " (point \"published\" (id (mqtt \"/t\")) (static 1))"
					 " (point \"both\" (id (modbus (input 5)) (mqtt \"/both\")) (access write-only))"
					 " (point \"plain\" (id (modbus (coil 3))) (access private)))");
	point_t*	points = config.devices[0]->points;

	ASSERT_EQ(points[0].space, SPACE_NONE);
	ASSERT_EQ(points[1].space, SPACE_NONE);
	ASSERT_EQ(strcmp(points[1].mqtt_topic, "/t"), 0);
	ASSERT_EQ(points[2].space, SPACE_INPUT);
	ASSERT_EQ(points[2].address, 5);
	ASSERT_EQ(strcmp(points[2].mqtt_topic, "/both"), 0);
	ASSERT_EQ(points[3].space, SPACE_COIL);
	ASSERT_EQ(points[3].address, 3);
	ASSERT_EQ(points[3].mqtt_topic, NULL);
}

TEST(ConfigPointAccessApplyToPointsWithoutAModbusId)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1) (mqtt \"/dev\"))"
					 " (point \"setpoint\" (id (mqtt \"/setpoint\")) (static 1))"
					 " (point \"locked\" (id (mqtt \"/locked\")) (static 1) (access read-only))"
					 " (point \"hidden\" (id (mqtt \"/hidden\")) (static 1) (access write-only))"
					 " (point \"mapped\" (id (modbus (holding 0))) (access write-only)))");
	point_t*	points = config.devices[0]->points;

	ASSERT_EQ(points[0].read_only, false);
	ASSERT_EQ(points[0].readable, true);		/* readable whatever the protocol */
	ASSERT_EQ(points[1].read_only, true);
	ASSERT_EQ(points[1].readable, true);
	ASSERT_EQ(points[2].read_only, false);
	ASSERT_EQ(points[2].readable, false);
	ASSERT_EQ(points[3].readable, false);
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"d\" (id (modbus (discrete 0)) (mqtt \"/d\")) (access private)))",
		     "can refuse client writes");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"d\" (id (modbus (discrete 0)) (mqtt \"/d\")) (access read-only)))",
		     "can refuse client writes");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"i\" (id (modbus (input 0)) (mqtt \"/i\")) (access read-only)))",
		     "can refuse client writes");
}

TEST(ConfigPointAccessHasFourValuesAndRefusesTheOldFlags)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1))"
					 " (point \"rw\" (id (modbus (holding 0))))"
					 " (point \"explicit\" (id (modbus (holding 1))) (access read-write))"
					 " (point \"ro\" (id (modbus (holding 2))) (access read-only))"
					 " (point \"wo\" (id (modbus (holding 3))) (access write-only))"
					 " (point \"pr\" (id (modbus (holding 4))) (access private))"
					 " (point \"bit\" (id (modbus (discrete 0))) (access write-only)))");
	point_t*	points = config.devices[0]->points;

	ASSERT_EQ(points[0].read_only || !points[0].readable, false);
	ASSERT_EQ(points[1].read_only || !points[1].readable, false);
	ASSERT_EQ(points[2].read_only, true);
	ASSERT_EQ(points[2].readable, true);
	ASSERT_EQ(points[3].read_only, false);
	ASSERT_EQ(points[3].readable, false);
	ASSERT_EQ(points[4].read_only, true);
	ASSERT_EQ(points[4].readable, false);
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (access sometimes)))", "access");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (access 1)))", "access");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (access read-only) (access private)))",
		     "option 'access' is given more than once");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) unwritable))",
		     "expected an option like (name value)");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) unreadable))",
		     "expected an option like (name value)");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (unwritable)))",
		     "unknown option 'unwritable'");
}

TEST(ConfigMqttFormMakesAnEndpointABroker)
{
	config_t	config = load_config_ok(
		"(endpoint \"broker\" (mqtt (username \"operator\") (password \"s3cret\")) (port 1884) (address \"127.0.0.1\")"
		" (seed 3) (idle-timeout-ms 5000))"
		" (device \"boiler\" (id (modbus 1) (mqtt \"/boiler\")) (endpoints \"broker\")"
		" (point \"t\" (id (mqtt \"/t\")) (static 1)))");
	const elk_endpoint_t* o = &config.endpoints[0].options;

	ASSERT_EQ(config.endpoint_count, 1);
	ASSERT_EQ(o->framing, ELK_FRAMING_MQTT);
	ASSERT_EQ(o->link.kind, ELK_LINK_TCP);
	ASSERT_EQ(o->link.tcp.port, 1884);
	ASSERT_EQ(o->link.tcp.idle_timeout_ms, 5000);
	ASSERT_EQ(o->seed, 3);
	ASSERT_EQ(o->mqtt.username, "operator");
	ASSERT_EQ(o->mqtt.password, "s3cret");
	ASSERT_EQ(o->mqtt.client_id, NULL);
	ASSERT_EQ(o->mqtt.retain, false);

	/* the same endpoint as the C API of a program gets: the options pass the same check */
	{
		elk_t*	ctx = NULL;

		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		DEFER(ts_defer_destroy, &ctx);
		ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "boiler", .ids = { ELK_MQTT("/boiler") } }), ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ctx, "boiler", "broker"), ELK_OK);
		ASSERT_MSG(elk_endpoint_check(ctx, o) == ELK_OK, "%s", elk_last_error(ctx));
	}

	/* the default port is 1883, and anonymous is the default */
	config = load_config_ok("(endpoint \"broker\" (mqtt)) (device \"d\" (id (mqtt \"/d\")) (endpoints \"broker\") (point \"p\" (id (mqtt \"/p\")) (static 1)))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, 1883);
	ASSERT_EQ(config.endpoints[0].options.mqtt.username, NULL);
#if WITH_TLS
	config = load_config_ok("(endpoint \"broker\" (mqtt) (tls (certificate \"tests/tls/server.pem\") (private-key \"tests/tls/server.key\") (ca-certificate \"tests/tls/ca.pem\")))"
				" (device \"d\" (id (mqtt \"/d\")) (endpoints \"broker\") (point \"p\" (id (mqtt \"/p\")) (static 1)))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, 8883);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.enabled, true);
#endif
}

TEST(ConfigMqttEndpointKeysAndDevicesAreChecked)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"e\" (modbus rtu) (mqtt)) (device \"d\" (id (modbus 1) (mqtt \"/d\")) (endpoints \"e\"))",
		  "write (modbus ...) or (mqtt ...), not both" },
		{ "(endpoint \"e\" (link udp) (mqtt)) (device \"d\" (id (modbus 1) (mqtt \"/d\")) (endpoints \"e\"))",
		  "framing mqtt is not valid on link udp" },
		{ "(endpoint \"e\" (link serial) (path \"/dev/ttyS0\") (mqtt)) (device \"d\" (id (modbus 1) (mqtt \"/d\")) (endpoints \"e\"))",
		  "framing mqtt is not valid on link serial" },
		{ "(endpoint \"e\" (mqtt (retain #t))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "retain" },
		{ "(endpoint \"e\" (mqtt (client-id \"x\"))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "client-id" },
		{ "(endpoint \"e\" (mqtt (password \"p\"))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "needs a user name" },
		{ "(endpoint \"e\" (mqtt (username \"xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx\"))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "at most 127 bytes" },
		{ "(endpoint \"e\" (mqtt) (baud 9600)) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "baud is not valid for transport mqtt" },
		{ "(endpoint \"e\" (mqtt) (frame-gap-ms 5)) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "frame-gap-ms" },
		{ "(endpoint \"e\" (mqtt) (path \"/dev/ttyS0\")) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "path" },
		/* a broker serves topics: its devices need a prefix, and need no unit id */
		{ "(endpoint \"e\" (mqtt)) (device \"d\" (id (modbus 1)) (endpoints \"e\"))", "is an MQTT broker and serves it, but it has no (id (mqtt" },
		{ "(endpoint \"e\" (mqtt)) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\") (point \"p\" (id (mqtt \"/p\")) (static 1)))", NULL },
		{ "(endpoint \"e\" (mqtt) (fault (kind disconnect))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", NULL },
		/* two devices with one unit id may share a broker, but not a Modbus endpoint */
		{ "(endpoint \"e\" (mqtt)) (device \"a\" (id (modbus 1) (mqtt \"/a\")) (endpoints \"e\")) (device \"b\" (id (modbus 1) (mqtt \"/b\")) (endpoints \"e\"))", NULL },
		{ "(endpoint \"m\" (port 1701)) (endpoint \"e\" (mqtt)) (device \"a\" (id (modbus 1) (mqtt \"/a\")) (endpoints \"m\" \"e\"))"
		  " (device \"b\" (id (modbus 1) (mqtt \"/b\")) (endpoints \"e\"))", NULL },
		{ "(endpoint \"m\" (port 1701)) (endpoint \"e\" (mqtt)) (device \"a\" (id (modbus 1) (mqtt \"/a\")) (endpoints \"m\" \"e\"))"
		  " (device \"b\" (id (modbus 1) (mqtt \"/b\")) (endpoints \"m\"))", "both use unit-id 1" },
		/* a device that has no unit id cannot be served by a Modbus endpoint, even one that serves a broker too */
		{ "(endpoint \"m\" (port 1701)) (endpoint \"e\" (mqtt)) (device \"a\" (id (mqtt \"/a\")) (endpoints \"m\" \"e\"))", "has no (id (modbus UNIT))" },
		{ "(endpoint \"e\" (mqtt) (http (port 1883))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "already the MQTT endpoint port" },
		{ "(endpoint \"a\" (mqtt) (port 1885)) (endpoint \"b\" (mqtt) (port 1885)) (device \"d\" (id (mqtt \"/d\")) (endpoints \"a\" \"b\"))", "port" },
#if !WITH_TLS
		{ "(endpoint \"e\" (mqtt) (tls (certificate \"c\") (private-key \"k\"))) (device \"d\" (id (mqtt \"/d\")) (endpoints \"e\"))", "built without TLS support" },
#endif
	};

	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigReaderSyntaxErrors)
{
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))", "syntax error: missing close paren");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))))", "syntax error: unexpected close paren");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (note \"abc", "syntax error: end of input encountered while in a string");
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))) #xyz", "syntax error: #xyz is not a number");
	/* a valid form before the broken one does not hide it */
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))) (device", "syntax error");
}

TEST(ConfigReadsFormsInOrder)
{
	ts_loaded_t	config = load_ok("(device \"dev-7\" (id (modbus 7)) (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev-3\" (id (modbus 3)) (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev-5\" (id (modbus 5)) (point \"holding-0\" (id (modbus (holding 0)))))");

	ASSERT_EQ(config.device_count, 3);
	ASSERT_EQ(config.devices[0]->unit_id, 7);
	ASSERT_EQ(config.devices[1]->unit_id, 3);
	ASSERT_EQ(config.devices[2]->unit_id, 5);
}

TEST(ConfigEmptyTextHasNoDevice)
{
	EXPECT_ERROR("", "the file has no (device ...) form");
	EXPECT_ERROR("  ; only a comment\n", "the file has no (device ...) form");
}

TEST(ConfigErrorsAreReadable)
{
	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 1))", "syntax error" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (statik 1)))", "unknown option 'statik'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-70000\" (id (modbus (holding 70000)))))", "between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static \"x\")))", "expected a number" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (ramp (from 0) (to 1))))", "can only be (static on/off)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0))))", "missing required option (to" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"other\" (id (modbus (holding 0)))))", "address is already used" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"holding-0\" (id (modbus (holding 1)))))",
		  "point 'holding-0': another point of the device has this name" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"a\" (id (modbus (holding 0))) (count 2) (access read-only)) (point \"a-2\" (id (modbus (holding 5))) (access read-only)))",
		  "point 'a-2': another point of the device has this name" },
		{ "(device \"dev-1\" (id (modbus 1) (mqtt \"/d\")) (point \"a\" (id (modbus (holding 0)) (mqtt \"/t\")) (access read-only)) (point \"b\" (id (modbus (holding 1)) (mqtt \"/t\")) (access read-only)))",
		  "point 'b': another point of the device publishes this mqtt topic" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop)) (fault (kind drop)))", "only one is allowed" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (frobnicate 1))", "unknown item 'frobnicate'" },
		{ "(endpoint (port 1)) (endpoint (port 2))" DEV, "expected (endpoint \"NAME\" ...)" },
		{ "(endpoint \"ep\" verbose)" DEV, "expected an option like (name value), got verbose" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) always))", "expected an option like (name value), got always" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 1e30))))", "too large for the step" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 9223372036854775808.0) (step 1) (mode bounce))))",
		  "too large for the step" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 9223372036854777856.0) (step 1) (mode bounce))))",
		  "too large for the step" },
		{ "(endpoint \"e\" (port 1))", "no (device" },
		{ "(endpoint \"ep\" (port 1601)) (device \"dev-1\" (id (modbus 1)) (endpoints \"ep\")) (device \"dev-1b\" (id (modbus 1)) (endpoints \"ep\"))",
		  "both use unit-id 1" },
		{ "(device \"dev-1\" (id (modbus 1))) (device \"dev-1b\" (id (modbus 1)))", NULL },	/* no endpoint: only simulated */
		{ "(oops)", "unknown top-level form 'oops'" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind exception) (code 4)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "expected one of: delay, drop, error, corrupt, disconnect, restart, sensor-disconnect" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 9)) (point \"holding-0\" (id (modbus (holding 0)))))", "code 9 is reserved" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 12)) (point \"holding-0\" (id (modbus (holding 0)))))", "must be between 1 and 11" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 0)) (point \"holding-0\" (id (modbus (holding 0)))))", "must be between 1 and 11" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code \"4\")) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "expected a whole number" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (code 4)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "code is only valid for kind error" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (code 4)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "code is only valid for kind error" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (delay-ms 100)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "delay-ms is only valid for kind delay" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 4) (delay-ms 100)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "delay-ms is only valid for kind delay" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (delay-ms 100)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "delay-ms is only valid for kind delay" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 4) (code 5)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "given more than once" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind disconnect) (delay-ms 100)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "delay-ms is only valid for kind delay" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind disconnect) (code 4)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "code is only valid for kind error" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind disconnect) (percent 101)) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 100" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (sine (offset 0) (amplitude 1))))",
		  "missing required option (period-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (sine (offset 0) (period-ms 100))))",
		  "missing required option (amplitude" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (sine (offset 0) (amplitude 1) (period-ms 0))))", "period-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (sine (offset 0) (amplitude 1) (period-ms 86400001))))",
		  "period-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (sine (offset 0) (amplitude 1) (period-ms 5) (speed 2))))",
		  "unknown option 'speed'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target 1))))", "missing required option (tau-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (tau-ms 100))))", "missing required option (target" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target 1) (tau-ms 0))))", "tau-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target 1) (tau-ms 10) (gain 0) (offset 3))))",
		  "gain must not be 0" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target \"x\") (tau-ms 10))))", "expected a number or a point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target (register 1)) (tau-ms 10))))",
		  "expected a number or a point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target (holding 9)) (tau-ms 10))))",
		  "lag target holding 9 is not the first address of a configured point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u32)) (point \"input-0\" (id (modbus (input 0))) (lag (target (holding 1)) (tau-ms 10))))",
		  "is not the first address of a configured point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target (input 0)) (tau-ms 10))))", "cannot follow itself" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (sine (offset 0) (amplitude 1) (period-ms 10))))",
		  "can only be (static on/off)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"discrete-0\" (id (modbus (discrete 0))) (lag (target 1) (tau-ms 10))))", "can only be (static on/off)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (static on) (noise (amplitude 1))))", "cannot have (noise" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (noise (amplitude 1))))", "needs a (static" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (noise (amplitude 1) (distribution cauchy))))",
		  "distribution" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (noise (every-ms 10))))",
		  "missing required option (amplitude" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (noise (amplitude -1))))", "0 or more" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (noise (amplitude 1) (every-ms 0))))", "every-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (sine (offset 0) (amplitude 1) (period-ms 10))))",
		  "only one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (sine (offset 0) (amplitude 1) (period-ms 10)) (lag (target 1) (tau-ms 10))))",
		  "only one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (ramp (from 0) (to 1)) (lag (target 1) (tau-ms 10))))",
		  "only one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation)))", "needs at least one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (after-ms 100))))", "needs at least one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (drift-per-hour 0))))",
		  "needs at least one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (noise-growth-per-hour -1))))",
		  "noise-growth-per-hour must be 0 or more" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (fail-after-ms -1))))", "fail-after-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (fail-after-ms 4294967296))))",
		  "fail-after-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (stuck-after-ms -5))))", "stuck-after-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (after-ms 4294967296) (drift-per-hour 1))))",
		  "after-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (fail-after-ms 5) (speed 2))))",
		  "unknown option 'speed'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (degradation (fail-after-ms 5))))", "needs a (static" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (static on) (degradation (drift-per-hour 1))))",
		  "only support stuck-after-ms and fail-after-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"discrete-0\" (id (modbus (discrete 0))) (static on) (degradation (noise-growth-per-hour 1))))",
		  "only support stuck-after-ms and fail-after-ms" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 1) (degradation (drift-per-hour \"x\"))))",
		  "drift-per-hour" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 1) (degradation (fail-after-ms 5))) (machine m (initial idle) (state idle (on-enter (set! (holding 0) 3)))))",
		  "machine cannot drive a ramp or modeled point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 4611686018427387904.0) (step 1) (mode bounce))))",
		  NULL },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 9223372036854775808.0) (step 1) (mode bounce))))",
		  "ramp range is too large for the step" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 9223372036854777856.0) (step 1) (mode bounce))))",
		  "ramp range is too large for the step" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (count 8193)))", "8192-point limit" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (count 8192)) (point \"coil-8192\" (id (modbus (coil 8192))) (static on)))", "8192-point limit" },
		{ "(endpoint \"ep\" (port 1601)) (device \"a\" (id (modbus 1)) (any-unit on) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))(device \"b\" (id (modbus 2)) (any-unit on) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "devices 'a' and 'b' both set any-unit" },
		{ "(device \"dev-1\" (id (modbus 1)) (any-unit maybe) (point \"holding-0\" (id (modbus (holding 0)))))", "any-unit" },
		{ "(endpoint \"ep\" (modbus rtu)) (device \"dev-0\" (id (modbus 0)) (any-unit on) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "not valid for RTU/ASCII" },
		{ "(endpoint \"ep\" (modbus ascii)) (device \"dev-250\" (id (modbus 250)) (any-unit on) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "not valid for RTU/ASCII" },
		{ "(endpoint \"ep\" (port 1601)) (device \"dev-2\" (id (modbus 1)) (any-unit on) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "both use unit-id 1" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (mode pdu)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "mode is only valid for kind corrupt" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind restart) (mode register)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "mode is only valid for kind corrupt" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigDefaults)
{
	config_t	config = load_config_ok("(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ts_loaded_t	loaded = load_ok("(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, ENDPOINT_DEFAULT_PORT);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.idle_timeout_ms, ENDPOINT_DEFAULT_IDLE_TIMEOUT_MS);
	ASSERT_EQ(config.endpoints[0].options.modbus.frame_gap_ms, 0);
	ASSERT_EQ(config.endpoints[0].options.modbus.baud, 0);
	ASSERT_EQ(config.endpoints[0].options.modbus.strict_t15, false);
	ASSERT_EQ(config.endpoints[0].options.modbus.broadcast_execute, false);
	ASSERT_EQ(loaded.devices[0]->unit_id, 1);

	config = load_config_ok("(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), XPORT_TCP);

	config = load_config_ok("(endpoint \"ep\")" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, ENDPOINT_DEFAULT_PORT);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.enabled, false);

	/* No (endpoint ...) form: no endpoint at all, the config only simulates the devices. */
	config = load_config_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	loaded = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoint_count, 0);
	ASSERT_EQ(loaded.devices[0]->endpoint_count, 0);
}

TEST(ConfigDeviceUnitIdIsOptionalUntilAnEndpointServesIt)
{
	ts_loaded_t	config = { 0 };

	static const struct cfg_case cases[] = {
		{ "(device \"pump\" (point \"holding-0\" (id (modbus (holding 0))))) (endpoint \"ep\")", "device 'pump': endpoint 'ep' serves it, but it has no (id (modbus UNIT))" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev\" (point \"holding-1\" (id (modbus (holding 1))))) (endpoint \"ep\")", "no (id (modbus UNIT))" },
		{ "(device \"dev\" (id))", "the id needs (modbus UNIT) or (mqtt" },
		{ "(device)", "expected (device \"NAME\" ...)" },
		{ "(device \"dev-1\" (id (modbus 1)) (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0)))))", "id is given more than once" },
		{ "(device \"boiler\" (id (modbus 1)) (point \"p\" (id (modbus (holding 0))) (access read-only)))\n"
		  "(device \"boiler\" (id (modbus 2)) (point \"p\" (id (modbus (holding 0))) (access read-only)))",
		  "2: device 'boiler': the name is already used by the device on line 1" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
	config = load_ok("(device \"dev-0\" (id (modbus 0)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->unit_id, 0);
	ASSERT_EQ(config.devices[0]->has_unit_id, true);

	/* A device with no id, or only an MQTT prefix, has no unit id: it simulates. */
	config = load_ok("(device \"pump\" (point \"level\" (static 2.5) (unit \"m\")))");
	ASSERT_EQ(config.devices[0]->has_unit_id, false);
	config = load_ok("(device \"pump\" (id (mqtt \"/pump\")) (point \"level\" (id (mqtt \"/level\")) (static 2.5)))");
	ASSERT_EQ(config.devices[0]->has_unit_id, false);
	ASSERT_EQ(strcmp(config.devices[0]->mqtt_prefix, "/pump"), 0);
}

TEST(ConfigAnyUnitDefaultsOffAllowsOneDevice)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(!config.devices[0]->any_unit);
	config = load_ok("(device \"dev-1\" (id (modbus 1)) (any-unit off) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(!config.devices[0]->any_unit);
	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev-2\" (id (modbus 2)) (any-unit on) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(!config.devices[0]->any_unit && config.devices[1]->any_unit);
	ASSERT_EQ(config.devices[1]->unit_id, 2);
	config = load_ok("(device \"dev-1\" (id (modbus 1)) (any-unit on) (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev-2\" (id (modbus 2)) (any-unit off) (point \"holding-0\" (id (modbus (holding 0)))))");
}

TEST(ConfigFaultIsParsed)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind delay) (delay-ms 300) (percent 40)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_DELAY));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DELAY].delay_ms, 300);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DELAY].percent, 40);
}

TEST(ConfigFaultExceptionAndCorruptAreParsed)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 4)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_ERROR));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].error_code, 4);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].percent, 100);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (percent 25)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_CORRUPT));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_CORRUPT].error_code, 0);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_CORRUPT].percent, 25);
}

TEST(ConfigErrorFaultCodeIsOptional)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind error)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_ERROR));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].error_code, 0);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].percent, 100);
}

TEST(ConfigFaultAcceptsEveryStandardExceptionCode)
{
	static const u8 codes[] = { 1, 2, 3, 4, 5, 6, 7, 8, 10, 11 };
	ts_loaded_t	config = { 0 };
	char		text[128];

	for (u32 i = 0; i < sizeof(codes) / sizeof(codes[0]); i++)
	{
		snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code %u)) (point \"holding-0\" (id (modbus (holding 0)))))",
			 codes[i]);
		config = load_ok(text);
		ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].error_code, codes[i]);
	}
}

TEST(ConfigAcceptsMultipleDifferentFaultKinds)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind delay) (delay-ms 200) (percent 30)) (fault (kind drop) (percent 20)) (fault (kind error) (code 4) (percent 10)) (fault (kind corrupt) (percent 5)) (fault (kind disconnect) (percent 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present,
		  (FAULT_BIT(FAULT_DELAY) | FAULT_BIT(FAULT_DROP) | FAULT_BIT(FAULT_ERROR) | FAULT_BIT(FAULT_CORRUPT) | FAULT_BIT(FAULT_DISCONNECT)));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DELAY].delay_ms, 200);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DELAY].percent, 30);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DROP].percent, 20);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].error_code, 4);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_ERROR].percent, 10);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_CORRUPT].percent, 5);
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DISCONNECT].percent, 1);
}

TEST(ConfigRejectsDuplicateFaultKind)
{
	static const char* const texts[] = {
		"(device \"dev-1\" (id (modbus 1)) (fault (kind delay) (delay-ms 1)) (fault (kind delay) (delay-ms 2)))",
		"(device \"dev-1\" (id (modbus 1)) (fault (kind drop)) (fault (kind drop)))",
		"(device \"dev-1\" (id (modbus 1)) (fault (kind error) (code 2)) (fault (kind error) (code 3)))",
		"(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt)) (fault (kind corrupt)))",
		"(device \"dev-1\" (id (modbus 1)) (fault (kind disconnect)) (fault (kind disconnect)))",
	};
	static const char* const kinds[] = { "delay", "drop", "error", "corrupt", "disconnect" };
	config_t	config = { 0 };
	char		err[256] = "";

	for (u32 i = 0; i < ARRAY_COUNT(texts); i++)
	{
		ASSERT_FAILURE(ts_load_config_text(texts[i], &config, err, sizeof(err)));
		ASSERT_EQ(strstr(err, "only one is allowed per kind") != NULL);
		ASSERT_EQ(strstr(err, kinds[i]) != NULL);
	}
}

TEST(ConfigDisconnectFaultModeRestrictions)
{
	ts_loaded_t	config = { 0 };
	char		err[256] = "";
	char		text[256];

	for (u32 i = 0; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		bool tcp_like = SERVER_MODES[i].transport == XPORT_TCP ||
				SERVER_MODES[i].transport == XPORT_RTU_TCP ||
				SERVER_MODES[i].transport == XPORT_ASCII_TCP;

		snprintf(text, sizeof(text),
			 "(endpoint \"ep\" %s%s) (device \"dev-1\" (id (modbus 1)) (fault (kind disconnect) (percent 20)) (point \"holding-0\" (id (modbus (holding 0)))))",
			 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option);
		if (tcp_like)
		{
			config = load_ok(text);
			ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_DISCONNECT));
			ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_DISCONNECT].percent, 20);
		}
		else
		{
			ASSERT_FAILURE(ts_load_devices(text, &config, err, sizeof(err)));
			ASSERT_EQ(strstr(err, "(fault (kind disconnect)) is not valid") != NULL);
			ASSERT_EQ(strstr(err, SERVER_MODES[i].name) != NULL);
		}
	}
}

TEST(ConfigFaultRestartAndSensorDisconnectAreParsed)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind restart) (percent 40)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_RESTART));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_RESTART].percent, 40);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind sensor-disconnect) (percent 60)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_SENSOR_DISCONNECT));
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_SENSOR_DISCONNECT].percent, 60);
}

TEST(ConfigFaultCorruptModesAreParsed)
{
	static const struct {
		const char*		text;
		fault_corrupt_mode_t	mode;
	} cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (percent 10)) (point \"holding-0\" (id (modbus (holding 0)))))", FAULT_CORRUPT_PDU },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (mode pdu) (percent 10)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  FAULT_CORRUPT_PDU },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (mode register) (percent 10)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  FAULT_CORRUPT_REGISTER },
	};
	ts_loaded_t	config = { 0 };

	for (u32 i = 0; i < ARRAY_COUNT(cases); i++)
	{
		config = load_ok(cases[i].text);
		ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_CORRUPT));
		ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_CORRUPT].corrupt_mode,
			  cases[i].mode);
	}

	config = load_ok("(endpoint \"ep\" (modbus rtu)) (device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (mode checksum) (percent 10)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_CORRUPT].corrupt_mode,
		  FAULT_CORRUPT_CHECKSUM);
}

TEST(ConfigCorruptChecksumModeRestrictions)
{
	ts_loaded_t	config = { 0 };
	char		text[256];

	for (u32 i = 0; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		snprintf(text, sizeof(text),
			 "(endpoint \"ep\" %s%s) (device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (mode checksum)) (point \"holding-0\" (id (modbus (holding 0)))))",
			 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option);
		if (SERVER_MODES[i].transport == XPORT_TCP)
		{
			EXPECT_ERROR(text, "checksum is not valid for transport tcp");
		}
		else
		{
			config = load_ok(text);
			ASSERT_EQ(config.devices[0]->faults.by_kind[FAULT_CORRUPT].corrupt_mode,
				  FAULT_CORRUPT_CHECKSUM);
		}
	}
}

TEST(ConfigRejectsChecksumOverlayInTcpEvenWhenInactive)
{
	ts_loaded_t	config = { 0 };

	EXPECT_ERROR(
		"(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)  (state idle (fault (kind corrupt) (mode checksum)))))",
		"checksum is not valid for transport tcp");

	config = load_ok("(endpoint \"ep\" (modbus rtu)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)  (state idle (fault (kind corrupt) (mode checksum)))))");
	{
		const fault_set_t* overlay =
			&config.devices[0]->machines->defs[0].states[0].faults;

		ASSERT_EQ(overlay->by_kind[FAULT_CORRUPT].corrupt_mode, FAULT_CORRUPT_CHECKSUM);
	}
}

TEST(ConfigFaultScheduleIsParsed)
{
	ts_loaded_t	config = { 0 };
	fault_t*	fault  = NULL;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 100) (count 2))           (step (after-ms 50) (count 3)))) (point \"holding-0\" (id (modbus (holding 0)))))");
	fault = &config.devices[0]->faults.by_kind[FAULT_DROP];
	ASSERT_EQ(config.devices[0]->faults.present, FAULT_BIT(FAULT_DROP));
	ASSERT_EQ(fault->schedule_count == 2 && fault->schedule_id != 0);
	ASSERT_EQ(fault->schedule[0].after_ms == 100 && fault->schedule[0].count == 2);
	ASSERT_EQ(fault->schedule[1].after_ms == 50 && fault->schedule[1].count == 3);
}

TEST(ConfigFaultScheduleRejectsBadShapes)
{
	char	text[1024];

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule)) (point \"holding-0\" (id (modbus (holding 0)))))", "schedule needs at least one" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (count 1)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "missing required option (after-ms ...)" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 1)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "missing required option (count ...)" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 1) (count 1) (bogus 2)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "unknown option 'bogus'" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 1) (after-ms 2) (count 1)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "given more than once" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms -1) (count 1)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "between 0 and 86400000" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 86400001) (count 1)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "between 0 and 86400000" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 1) (count 0)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "between 1 and 1000000" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule (step (after-ms 1) (count 1000001)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "between 1 and 1000000" },
		{ "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (percent 5) (schedule (step (after-ms 1) (count 1)))) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "percent cannot be combined with schedule" },
	};
	run_cases(cases, ARRAY_COUNT(cases));

EXPECT_ERROR(gen_text(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (fault (kind drop) (schedule",
			      " (step (after-ms 1) (count 1))", TRIGGER_MAX_STEPS + 1, ")) (holding 0))"),
		     "schedule has more than 8 steps");
}

TEST(ConfigExceptionStatus)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (exception-status 255) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->exception_status, 255);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->exception_status, 0);

	char		err[256] = "";

	ASSERT_FAILURE(ts_load_devices("(device \"dev-1\" (id (modbus 1)) (exception-status 256) (point \"holding-0\" (id (modbus (holding 0)))))", &config, err, sizeof(err)));
	ASSERT_EQ(strstr(err, "between 0 and 255") != NULL);
}

TEST(ConfigReportServerId)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (server-id 42) (run-indicator 0) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->server_id, 42);
	ASSERT_EQ(config.devices[0]->run_indicator, 0);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->server_id, 0);
	ASSERT_EQ(config.devices[0]->run_indicator, 0xFF);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (server-id 256) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (run-indicator 256) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 255" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigServerIdAdditionalData)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (server-id-additional-data \"00fFa510\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->server_id_additional_data_size, 4);
	ASSERT_EQ(config.devices[0]->server_id_additional_data[0], 0x00);
	ASSERT_EQ(config.devices[0]->server_id_additional_data[1], 0xFF);
	ASSERT_EQ(config.devices[0]->server_id_additional_data[2], 0xA5);
	ASSERT_EQ(config.devices[0]->server_id_additional_data[3], 0x10);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (server-id-additional-data \"\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->server_id_additional_data_size, 0);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->server_id_additional_data_size, 0);

	char		hex[2 * (DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX + 1) + 1];
	char		text[sizeof(hex) + 64];

	for (u32 i = 0; i < 2 * DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX; i++)
		hex[i] = (i % 2 == 0) ? 'A' : (char)('0' + (i / 2) % 10);
	hex[2 * DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (server-id-additional-data \"%s\"))", hex);

	config = load_ok(text);
	ASSERT_EQ(config.devices[0]->server_id_additional_data_size,
		  DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX);
	ASSERT_EQ(config.devices[0]->server_id_additional_data[0], 0xA0);
	ASSERT_EQ(config.devices[0]->server_id_additional_data[DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX - 1],
		  0xA8);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (server-id-additional-data \"abc\"))", "even number of hex digits" },
		{ "(device \"dev-1\" (id (modbus 1)) (server-id-additional-data \"00gg\"))", "invalid hex digit" },
		{ "(device \"dev-1\" (id (modbus 1)) (server-id-additional-data 1234))", "expected text in double quotes" },
	};
	run_cases(cases, ARRAY_COUNT(cases));

	char		err[256] = "";

	memset(hex, '0', sizeof(hex) - 1);
	hex[sizeof(hex) - 1] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (server-id-additional-data \"%s\"))", hex);

	ASSERT_FAILURE(ts_load_devices(text, &config, err, sizeof(err)));
	ASSERT_EQ(strstr(err, "too many hex digits") != NULL);
	ASSERT_EQ(strstr(err, "249 bytes") != NULL);
}

TEST(ConfigComStatus)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (com-status 65535) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->com_status, 0xFFFF);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (com-status 0) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->com_status, 0);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->com_status, 0);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (com-status 1) (point \"holding-0\" (id (modbus (holding 0)))))", "must be 0 (ready) or 65535 (busy)" },
		{ "(device \"dev-1\" (id (modbus 1)) (com-status 65534) (point \"holding-0\" (id (modbus (holding 0)))))", "must be 0 (ready) or 65535 (busy)" },
		{ "(device \"dev-1\" (id (modbus 1)) (com-status -1) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (com-status 65536) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (com-status \"busy\") (point \"holding-0\" (id (modbus (holding 0)))))", "whole number" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigComEvents)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (com-event 0) (com-event 255) (com-event 7) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->com_event_log_count, 3);
	ASSERT_EQ(config.devices[0]->com_events[0], 0);
	ASSERT_EQ(config.devices[0]->com_events[1], 255);
	ASSERT_EQ(config.devices[0]->com_events[2], 7);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->com_event_log_count, 0);

	char		text[4096];

	gen_text(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))", " (com-event @)", DEVICE_MAX_COM_EVENTS, ")");
	config = load_ok(text);
	ASSERT_EQ(config.devices[0]->com_event_log_count, DEVICE_MAX_COM_EVENTS);
	for (u32 i = 0; i < DEVICE_MAX_COM_EVENTS; i++)
		ASSERT_EQ(config.devices[0]->com_events[i], (u8)i);

	gen_text(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))", " (com-event @)", DEVICE_MAX_COM_EVENTS + 1, ")");
	EXPECT_ERROR(text, "too many (com-event ...) entries (max 64)");

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (com-event 256) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (com-event -1) (point \"holding-0\" (id (modbus (holding 0)))))", "between 0 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (com-event \"x\") (point \"holding-0\" (id (modbus (holding 0)))))", "whole number" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigDeviceIdentification)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_VENDOR_NAME], "elk");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_PRODUCT_CODE], "elk");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_MAJOR_MINOR_REVISION], "1.0");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_VENDOR_URL][0], '\0');

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (vendor-name \"Acme\") (product-code \"P1\") (major-minor-revision \"2.3\") (vendor-url \"https://acme.invalid\") (product-name \"Sim\") (model-name \"M\") (user-application-name \"App\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_VENDOR_NAME], "Acme");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_PRODUCT_CODE], "P1");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_MAJOR_MINOR_REVISION], "2.3");
	ASSERT_EQ(strcmp(config.devices[0]->device_id[DEVICE_ID_VENDOR_URL], "https://acme.invalid") == 0);
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_PRODUCT_NAME], "Sim");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_MODEL_NAME], "M");
	ASSERT_EQ(config.devices[0]->device_id[DEVICE_ID_USER_APPLICATION_NAME], "App");

	char		err[512] = "";
	char		text[512];
	char		longv[246];

	memset(longv, 'x', 245);
	longv[245] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (vendor-name \"%s\") (point \"holding-0\" (id (modbus (holding 0)))))", longv);
	ASSERT_FAILURE(ts_load_devices(text, &config, err, sizeof(err)));
	ASSERT_EQ(strstr(err, "vendor-name is too long") != NULL);
	ASSERT_EQ(strstr(err, "FC 43 / 0x2B MEI 14") != NULL);

	char		maxv[245];

	memset(maxv, 'V', 244);
	maxv[244] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (vendor-name \"%s\") (point \"holding-0\" (id (modbus (holding 0)))))", maxv);
	config = load_ok(text);
	ASSERT_EQ(strlen(config.devices[0]->device_id[DEVICE_ID_VENDOR_NAME]), 244);
}

TEST(ConfigDeviceIdObject)
{
	ts_loaded_t	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->extended_id_count, 0);

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (device-id-object 200 \"last\") (device-id-object 128 \"first\") (device-id-object 150 \"middle\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.devices[0]->extended_id_count, 3);
	ASSERT_EQ(config.devices[0]->extended_id[0].id, 128);
	ASSERT_EQ(config.devices[0]->extended_id[0].value, "first");
	ASSERT_EQ(config.devices[0]->extended_id[1].id, 150);
	ASSERT_EQ(config.devices[0]->extended_id[1].value, "middle");
	ASSERT_EQ(config.devices[0]->extended_id[2].id, 200);
	ASSERT_EQ(config.devices[0]->extended_id[2].value, "last");

	char		text[2048];
	u32		off = 0;
	char		buf[80];

	off += (u32)snprintf(text + off, sizeof(text) - off, "(device \"dev-1\" (id (modbus 1))");
	for (u32 i = 0; i < DEVICE_MAX_EXTENDED_IDS; i++)
		off += (u32)snprintf(text + off, sizeof(text) - off,
				    " (device-id-object %u \"v%u\")", 128 + i, i);
	off += (u32)snprintf(text + off, sizeof(text) - off, " (point \"holding-0\" (id (modbus (holding 0)))))");
	config = load_ok(text);
	ASSERT_EQ(config.devices[0]->extended_id_count, DEVICE_MAX_EXTENDED_IDS);
	ASSERT_EQ(config.devices[0]->extended_id[0].id, 128);
	ASSERT_EQ(config.devices[0]->extended_id[DEVICE_MAX_EXTENDED_IDS - 1].id, 159);
	snprintf(buf, sizeof(buf), "v%d", DEVICE_MAX_EXTENDED_IDS - 1);
	ASSERT_EQ(config.devices[0]->extended_id[DEVICE_MAX_EXTENDED_IDS - 1].value, buf);

	config = (ts_loaded_t){ 0 };
	off = 0;
	off += (u32)snprintf(text + off, sizeof(text) - off, "(device \"dev-1\" (id (modbus 1))");
	for (u32 i = 0; i <= DEVICE_MAX_EXTENDED_IDS; i++)
		off += (u32)snprintf(text + off, sizeof(text) - off,
				    " (device-id-object %u \"v%u\")", 128 + i, i);
	off += (u32)snprintf(text + off, sizeof(text) - off, " (point \"holding-0\" (id (modbus (holding 0)))))");
	EXPECT_ERROR(text, "too many device-id-object entries (max 32)");

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (device-id-object 127 \"x\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "device-id-object ID must be between 128 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (device-id-object 256 \"x\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "device-id-object ID must be between 128 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (device-id-object 200 \"a\") (device-id-object 200 \"b\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "device-id-object 200 is configured more than once" },
		{ "(device \"dev-1\" (id (modbus 1)) (device-id-object 128 \"\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "device-id-object text must not be empty" },
	};
	run_cases(cases, ARRAY_COUNT(cases));

	char		longv[246];

	memset(longv, 'x', 245);
	longv[245] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (device-id-object 128 \"%s\") (point \"holding-0\" (id (modbus (holding 0)))))", longv);
	EXPECT_ERROR(text, "device-id-object text is too long");
}

TEST(ConfigWithoutTextIsAnError)
{
	config_t	config = { 0 };
	arena_t*	persist = ARENA_ALLOC();
	arena_t*	scratch = ARENA_ALLOC();

	DEFER(ts_defer_arena_release, &persist);
	DEFER(ts_defer_arena_release, &scratch);
	ASSERT_FAILURE(config_load(persist, scratch, NULL, NULL, NULL, 0, 0, &config));
	ASSERT_EQ(strstr(config.error, "no config text") != NULL);
}

/* Fails to load `text` and returns the exact error in `e`. */
static void
load_error(const char* text, char* e, u32 size)
{
	config_t	c = { 0 };

	ASSERT_MSG(!ts_load_config_text(text, &c, e, size), "config loaded: %s", text);
}

TEST(ConfigErrorNamesTheLineOfTheOption)
{
	char	e[512] = "";

	/* An option of an endpoint written over several lines: the option's own line. */
	load_error("(endpoint \"ep\"\n \n  (port 99999))\n(device \"dev-1\" (id (modbus 1)))", e, sizeof(e));
	ASSERT_MSG(strcmp(e, "line 3: (port 99999): must be between 1 and 65535") == 0, "got: %s", e);

	/* An option nested two levels deep in a multi-line top-level form. */
	load_error("; comment\n\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 1) (bogus 5)))", e, sizeof(e));
	ASSERT_MSG(strncmp(e, "line 3: point: unknown option 'bogus'", 37) == 0, "got: %s", e);

	/* A duplicated option is blamed on the second one. */
	load_error("(device \"dev-1\"\n"
		   "  (id (modbus 1))\n"
		   "  (point \"holding-0\"\n"
		   " (id (modbus (holding 0))) (static 1) (static 2)))", e, sizeof(e));
	ASSERT_MSG(strcmp(e, "line 4: point: option 'static' is given more than once") == 0, "got: %s", e);
}

TEST(ConfigErrorNamesTheLineOfTheForm)
{
	char	e[512] = "";

	/* An error about the form as a whole is on the line of its head, not where it ends. */
	load_error("\n\n(device\n  \"a\")\n(endpoint \"ep\")", e, sizeof(e));
	ASSERT_MSG(strncmp(e, "line 3: device 'a': endpoint 'ep' serves it", 43) == 0, "got: %s", e);
	load_error("(device \"dev-1\" (id (modbus 1)))\n\n(frob 1)", e, sizeof(e));
	ASSERT_MSG(strncmp(e, "line 3: unknown top-level form 'frob'", 37) == 0, "got: %s", e);

	/* A deferred action body is blamed on its (on-write ...) form and names the point. */
	load_error("(device \"dev-1\"\n"
		   "  (id (modbus 1))\n"
		   "  (point \"holding-0\"\n"
		   " (id (modbus (holding 0))) (static 1) (on-write (frob 1))))", e, sizeof(e));
	ASSERT_MSG(strcmp(e, "line 4: device 'dev-1': point 'holding-0' on-write: unknown action frob") == 0,
		   "got: %s", e);

	/* Checks across forms name the form that is at fault. */
	load_error("(endpoint \"a\" (port 1502))\n(endpoint \"b\" (port 1502))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\"))", e, sizeof(e));
	ASSERT_MSG(strncmp(e, "line 2: endpoints 'a' and 'b' both listen on TCP port 1502", 58) == 0, "got: %s", e);
	load_error("(endpoint \"ep\" (port 1502))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\"))\n(device \"dev-1b\" (id (modbus 1)) (endpoints \"ep\"))", e, sizeof(e));
	ASSERT_MSG(strncmp(e, "line 3: devices ", 16) == 0, "got: %s", e);

	/* Not about a form: no line. */
	load_error("", e, sizeof(e));
	ASSERT_MSG(strcmp(e, "the file has no (device ...) form") == 0, "got: %s", e);
}

TEST(ConfigSyntaxErrorNamesALine)
{
	char	e[512] = "";

	/* A form that is never closed: the line it was opened on. */
	load_error("(device \"dev-1\" (id (modbus 1)))\n\n; note\n(device \"dev-2\" (id (modbus 2))", e, sizeof(e));
	ASSERT_MSG(strcmp(e, "line 4: syntax error: missing close paren") == 0, "got: %s", e);
	/* A stray close paren: its own line. */
	load_error("(device \"dev-1\" (id (modbus 1)))\n  )\n", e, sizeof(e));
	ASSERT_MSG(strcmp(e, "line 2: syntax error: unexpected close paren") == 0, "got: %s", e);
	load_error("#| a\nb |#\n(device \"dev-1\" (id (modbus 1)) (note \"abc", e, sizeof(e));
	ASSERT_MSG(strncmp(e, "line 3: syntax error: ", 22) == 0, "got: %s", e);
}

TEST(ConfigFileErrorNamesTheFile)
{
	config_t	c = { 0 };
	arena_t*	persist = ARENA_ALLOC();
	arena_t*	scratch = ARENA_ALLOC();

	DEFER(ts_defer_arena_release, &persist);
	DEFER(ts_defer_arena_release, &scratch);
	ASSERT_FAILURE(config_load(persist, scratch, "(device \"dev\" (id (modbus 70000)))", "plc.scm", NULL, 0, 0, &c));
	ASSERT_MSG(strcmp(c.error, "plc.scm:1: (modbus 70000): expected (modbus UNIT) with a whole number between 0 and 255") == 0, "got: %s", c.error);
	ASSERT_FAILURE(config_load(persist, scratch, "", "plc.scm", NULL, 0, 0, &c));
	ASSERT_MSG(strcmp(c.error, "plc.scm: the file has no (device ...) form") == 0, "got: %s", c.error);
}

TEST(ConfigBoolWords)
{
	ts_loaded_t	config = { 0 };
	u16		out = 9;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (static yes)) (point \"coil-1\" (id (modbus (coil 1))) (static #f)) (point \"coil-2\" (id (modbus (coil 2))) (static 1)))");
	device_read(config.devices[0], SPACE_COIL, 0, 1, &out);
	ASSERT_EQ(out, 1);
	device_read(config.devices[0], SPACE_COIL, 1, 1, &out);
	ASSERT_EQ(out, 0);
	device_read(config.devices[0], SPACE_COIL, 2, 1, &out);
	ASSERT_EQ(out, 1);
}

TEST(ConfigFileRecords)
{
	ts_loaded_t	config = { 0 };
	u16		out[3] = { 0, 0, 0 };

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (file 1 (record 0 4660 22136)) (file 4 (record 10 1 2 3)))");
	ASSERT_SUCCESS(device_read_file_records(config.devices[0], 1, 0, 2, out));
	ASSERT_EQ(out[0] == 0x1234 && out[1] == 0x5678);
	ASSERT_SUCCESS(device_read_file_records(config.devices[0], 4, 10, 3, out));
	ASSERT_EQ(out[0] == 1 && out[1] == 2 && out[2] == 3);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (file 1))", "at least one (record" },
		{ "(device \"dev-1\" (id (modbus 1)) (file 1 (record 0)))", "(record REC_NO VALUE" },
		{ "(device \"dev-1\" (id (modbus 1)) (file 1 (record 10000 1)))", "between 0 and 9999" },
		{ "(device \"dev-1\" (id (modbus 1)) (file 0 (record 0 1)))", "between 1 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (file 65536 (record 0 1)))", "between 1 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (file 1 (record 0 65536)))", "between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (file 1 (record 0 1 2) (record 1 3)))", "overlaps another record" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigFifoQueues)
{
	ts_loaded_t	config = { 0 };
	u16		out[3] = { 0, 0, 0 };
	u16		count  = 0;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (fifo 0 (values 4660 22136)) (fifo 1000 (values)))");
	ASSERT_SUCCESS(device_read_fifo(config.devices[0], 0, &count, out));
	ASSERT_EQ(count, 2);
	ASSERT_EQ(out[0] == 0x1234 && out[1] == 0x5678);
	ASSERT_SUCCESS(device_read_fifo(config.devices[0], 1000, &count, out));
	ASSERT_EQ(count, 0);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (fifo))", "expected (fifo ADDRESS (values" },
		{ "(device \"dev-1\" (id (modbus 1)) (fifo 0 1))", "expected (values" },
		{ "(device \"dev-1\" (id (modbus 1)) (fifo 65536 (values)))", "between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (fifo 0 (vals)))", "expected (values" },
		{ "(device \"dev-1\" (id (modbus 1)) (fifo 0 (values 65536)))", "between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (fifo 0 (values \"x\")))", "whole numbers" },
		{ "(device \"dev-1\" (id (modbus 1)) (fifo 0 (values 1)) (fifo 0 (values 2)))", "already defined" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigCanopenObjects)
{
	ts_loaded_t			config = { 0 };
	const device_canopen_object_t*	obj = NULL;
	u8				out[4] = { 0, 0, 0, 0 };

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (canopen-object 5 #x6041 0 \"00fFa510\") (canopen-object 127 0 255 \"aB\"))");
	ASSERT_EQ(config.devices[0]->canopen_object_count, 2);
	obj = device_find_canopen_object(config.devices[0], 5, 0x6041, 0);
	ASSERT_SUCCESS(obj != NULL);
	ASSERT_EQ(obj->node_id == 5 && obj->index == 0x6041 && obj->subindex == 0);
	ASSERT_EQ(obj->length, 4);
	ASSERT_EQ(obj->data[0] == 0x00 && obj->data[1] == 0xFF && obj->data[2] == 0xA5 && obj->data[3] == 0x10);
	ASSERT_SUCCESS(device_canopen_read(config.devices[0], 5, 0x6041, 0, 1, 2, out));
	ASSERT_EQ(out[0] == 0xFF && out[1] == 0xA5);

	obj = device_find_canopen_object(config.devices[0], 127, 0, 255);
	ASSERT_SUCCESS(obj != NULL);
	ASSERT_EQ(obj->length == 1 && obj->data[0] == 0xAB);
	ASSERT_SUCCESS(device_find_canopen_object(config.devices[0], 5, 0x6041, 1) == NULL);

	char		hex[2 * (DEVICE_MAX_CANOPEN_OBJECT_BYTES + 1) + 1];
	char		text[4096];
	for (u32 i = 0; i < 2 * DEVICE_MAX_CANOPEN_OBJECT_BYTES; i++)
		hex[i] = (i % 2 == 0) ? 'A' : (char)('0' + (i / 2) % 10);
	hex[2 * DEVICE_MAX_CANOPEN_OBJECT_BYTES] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 \"%s\"))", hex);

	config = load_ok(text);
	obj = device_find_canopen_object(config.devices[0], 1, 0, 0);
	ASSERT_SUCCESS(obj != NULL);
	ASSERT_EQ(obj->length, DEVICE_MAX_CANOPEN_OBJECT_BYTES);
	ASSERT_EQ(obj->data[0], 0xA0);
	ASSERT_EQ(obj->data[DEVICE_MAX_CANOPEN_OBJECT_BYTES - 1], 0xA7);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0))", "expected (canopen-object NODE INDEX" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object \"1\" 0 0 \"00\"))", "expected (canopen-object NODE INDEX" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 0 0 0 \"00\"))", "node must be between 1 and 127" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 128 0 0 \"00\"))", "node must be between 1 and 127" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 -1 0 \"00\"))", "index must be between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 65536 0 \"00\"))", "index must be between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 -1 \"00\"))", "subindex must be between 0 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 256 \"00\"))", "subindex must be between 0 and 255" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 1234))", "HEXBYTES must be in double quotes" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 \"\"))", "too few hex digits" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 \"abc\"))", "even number of hex digits" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 \"00gg\"))", "invalid hex digit" },
		{ "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 \"00\") (canopen-object 1 0 0 \"11\"))",
		  "already configured" },
	};
	run_cases(cases, ARRAY_COUNT(cases));

	char		err[1024] = "";
	memset(hex, '0', sizeof(hex) - 1);
	hex[sizeof(hex) - 1] = '\0';
	snprintf(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (canopen-object 1 0 0 \"%s\"))", hex);

	ASSERT_FAILURE(ts_load_devices(text, &config, err, sizeof(err)));
	ASSERT_EQ(strstr(err, "too many hex digits") != NULL);
	ASSERT_EQ(strstr(err, "238 bytes") != NULL);

	char		entry[80];

	strcpy(text, "(device \"dev-1\" (id (modbus 1))");
	for (u32 i = 0; i < DEVICE_MAX_CANOPEN_OBJECTS; i++)
	{
		snprintf(entry, sizeof(entry), " (canopen-object %u 0 0 \"00\")", i + 1);
		strcat(text, entry);
	}
	snprintf(entry, sizeof(entry), " (canopen-object %u 0 0 \"00\"))", DEVICE_MAX_CANOPEN_OBJECTS + 1);
	strcat(text, entry);

	EXPECT_ERROR(text, "too many CANopen objects");
}

TEST(ConfigServerBind)
{
	static const struct {
		const char*	text;
		const char*	address;
	} loads[] = {
		{ "(endpoint \"ep\" (address \"127.0.0.1\"))" DEV, "127.0.0.1" },
		{ "(endpoint \"ep\")" DEV, "127.0.0.1" },
		{ "(endpoint \"ep\" (address \"0.0.0.0\"))" DEV, "0.0.0.0" },
		{ "(endpoint \"ep\" (address \"::1\"))" DEV, "::1" },
		{ "(endpoint \"ep\" (modbus rtu) (address \"::\"))" DEV, "::" },
		/* A host name is kept as written; it is resolved when the server is created or checked. */
		{ "(endpoint \"ep\" (address \"localhost\"))" DEV, "localhost" },
		{ "(endpoint \"ep\" (link udp) (address \"sim-1.lab_x\"))" DEV, "sim-1.lab_x" },
	};
	char	text[320];
	char	address[ENDPOINT_BIND_MAX + 8];

	for (u32 i = 0; i < ARRAY_COUNT(loads); i++)
	{
		config_t	config = load_config_ok(loads[i].text);

		if (strcmp(config.endpoints[0].options.link.tcp.address, loads[i].address) != 0)
			fprintf(stderr, "wrong address for: %s\n", loads[i].text);
		ASSERT_EQ(config.endpoints[0].options.link.tcp.address, loads[i].address);
	}
	EXPECT_ERROR("(endpoint \"ep\" (address \"bad host!\"))" DEV, "or a host name");
	EXPECT_ERROR("(endpoint \"ep\" (address \"\"))" DEV, "or a host name");

	memset(address, 'a', ENDPOINT_BIND_MAX);
	address[ENDPOINT_BIND_MAX] = '\0';
	snprintf(text, sizeof(text), "(endpoint \"ep\" (address \"%s\"))" DEV, address);
	EXPECT_ERROR(text, "too long");
}

/* Server line keys (timing, serial line and broadcast options): accepted values and rejected ones. */
TEST(ConfigServerLineKeys)
{
	enum { IDLE, GAP, BAUD, SEED, BROADCAST, DATA_BITS, PARITY, STOP_BITS };
	static const struct {
		const char*	text;
		u32		key;
		u32		value;
	} loads[] = {
		{ "(endpoint \"ep\" (idle-timeout-ms 5000))" DEV, IDLE, 5000 },
		{ "(endpoint \"ep\" (modbus rtu) (idle-timeout-ms 0))" DEV, IDLE, 0 },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (frame-gap-ms 5)))" DEV, GAP, 5 },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (baud 9600))" DEV, BAUD, 9600 },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (seed 3) (baud 115200))" DEV, BAUD, 115200 },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (seed 3) (baud 115200))" DEV, SEED, 3 },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (broadcast-execute on)))" DEV, BROADCAST, true },
		{ "(endpoint \"ep\" (modbus rtu (broadcast-execute off)))" DEV, BROADCAST, false },
		{ "(endpoint \"ep\" (link serial) (modbus rtu (broadcast-execute yes)) (path \"/dev/ttyS0\"))" DEV, BROADCAST, true },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (broadcast-execute #f)))" DEV, BROADCAST, false },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (data-bits 7))" DEV, DATA_BITS, 7 },
		{ "(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (data-bits 8))" DEV, DATA_BITS, 8 },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (parity none))" DEV, PARITY, PARITY_NONE },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (parity even))" DEV, PARITY, PARITY_EVEN },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (parity odd))" DEV, PARITY, PARITY_ODD },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (parity mark))" DEV, PARITY, PARITY_MARK },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (parity space))" DEV, PARITY, PARITY_SPACE },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (stop-bits 1))" DEV, STOP_BITS, 1 },
		{ "(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (stop-bits 2))" DEV, STOP_BITS, 2 },
	};
	static const struct cfg_case rejects[] = {
		{ "(endpoint \"ep\" (idle-timeout-ms -1))" DEV, "between 0 and 86400000" },
		{ "(endpoint \"ep\" (modbus rtu) (idle-timeout-ms 86400001))" DEV, "between 0 and 86400000" },
		{ "(endpoint \"ep\" (idle-timeout-ms nope))" DEV, "whole number" },
		{ "(endpoint \"ep\" (link fd) (modbus rtu))" DEV, "expected one of" },
		{ "(endpoint \"ep\" (link fd) (modbus ascii))" DEV, "expected one of" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (frame-gap-ms 0)))" DEV, "between 1 and 60000" },
		{ "(endpoint \"ep\" (modbus rtu (frame-gap-ms 60001)))" DEV, "between 1 and 60000" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (frame-gap-ms nope)))" DEV, "whole number" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (baud 0))" DEV, "between 1 and 4000000" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (baud 4000001))" DEV, "between 1 and 4000000" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (baud nope))" DEV, "whole number" },
		{ "(endpoint \"ep\" (modbus rtu (baud 12345)))" DEV, "standard termios rate" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (broadcast-execute maybe)))" DEV, "expected on or off" },
		{ "(endpoint \"ep\" (modbus rtu (broadcast-execute 2)))" DEV, "expected on or off" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (data-bits 0))" DEV, "between 7 and 8" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (data-bits 9))" DEV, "between 7 and 8" },
		{ "(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (data-bits nope))" DEV, "whole number" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (data-bits 7))" DEV, "data-bits is not valid for transport rtu-pty" },
		{ "(endpoint \"ep\" (data-bits 8))" DEV, "data-bits is not valid for transport tcp" },
		{ "(endpoint \"ep\" (modbus rtu) (data-bits 7))" DEV, "data-bits is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (parity nope))" DEV, "expected one of: none, even, odd, mark, space" },
		{ "(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (parity 1))" DEV,
		  "expected one of: none, even, odd, mark, space" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (stop-bits 0))" DEV, "between 1 and 2" },
		{ "(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (stop-bits 3))" DEV, "between 1 and 2" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (stop-bits nope))" DEV, "whole number" },
	};

	for (u32 i = 0; i < ARRAY_COUNT(loads); i++)
	{
		config_t	config = load_config_ok(loads[i].text);
		u32		got[] = { [IDLE] = config.endpoints[0].options.link.tcp.idle_timeout_ms, [GAP] = config.endpoints[0].options.modbus.frame_gap_ms,
					  [BAUD] = config.endpoints[0].options.link.serial.baud, [SEED] = (u32)config.endpoints[0].options.seed,
					  [BROADCAST] = config.endpoints[0].options.modbus.broadcast_execute,
					  [DATA_BITS] = config.endpoints[0].options.link.serial.data_bits, [PARITY] = (u32)config.endpoints[0].options.link.serial.parity,
					  [STOP_BITS] = config.endpoints[0].options.link.serial.stop_bits };

		if (got[loads[i].key] != loads[i].value)
			fprintf(stderr, "wrong value for: %s\n", loads[i].text);
		ASSERT_EQ(got[loads[i].key], loads[i].value);
	}
	run_cases(rejects, ARRAY_COUNT(rejects));
}

TEST(ConfigServerModeAndPath)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (modbus bogus))" DEV, "expected (modbus mbap|rtu|ascii" },
		{ "(endpoint \"ep\" (link \"tcp\"))" DEV, "expected one of" },
		{ "(endpoint \"ep\" (link fd))" DEV, "expected one of" },
		{ "(endpoint \"ep\" (link udp) (modbus mbap) (modbus rtu))" DEV, "" },
		{ "(endpoint \"ep\" (link serial) (modbus rtu))" DEV, "(path ...) is required" },
		{ "(endpoint \"ep\" (link serial) (modbus ascii))" DEV, "(path ...) is required" },
		{ "(endpoint \"ep\" (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (modbus rtu) (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (modbus ascii) (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
	};
	config_t	config;
	char		path[ENDPOINT_PATH_MAX + 1];
	char		text[ENDPOINT_PATH_MAX + 512];

	for (u32 i = 0; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		snprintf(text, sizeof(text), "(endpoint \"ep\" %s%s)" DEV,
			 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option);
		config = load_config_ok(text);
		ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), SERVER_MODES[i].transport);
		if (*SERVER_MODES[i].path_option)
			ASSERT_EQ(config.endpoints[0].options.link.serial.path, "/dev/ttyS0");
	}

	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyUSB0\"))" DEV);
	ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), XPORT_RTU_DEVICE);
	ASSERT_EQ(config.endpoints[0].options.link.serial.path, "/dev/ttyUSB0");
	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyUSB1\"))" DEV);
	ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), XPORT_ASCII_DEVICE);
	ASSERT_EQ(config.endpoints[0].options.link.serial.path, "/dev/ttyUSB1");
	run_cases(cases, ARRAY_COUNT(cases));

	memset(path, 'x', ENDPOINT_PATH_MAX - 1);
	path[ENDPOINT_PATH_MAX - 1] = '\0';
	snprintf(text, sizeof(text), "(endpoint \"ep\" (link serial) (modbus rtu) (path \"%s\"))" DEV, path);
	config = load_config_ok(text);
	ASSERT_EQ(strlen(config.endpoints[0].options.link.serial.path), ENDPOINT_PATH_MAX - 1);

	memset(path, 'x', ENDPOINT_PATH_MAX);
	path[ENDPOINT_PATH_MAX] = '\0';
	snprintf(text, sizeof(text), "(endpoint \"ep\" (link serial) (modbus rtu) (path \"%s\"))" DEV, path);
	EXPECT_ERROR(text, "path is too long");
	EXPECT_ERROR(text, "255 characters");
}

#if WITH_TLS
TEST(ConfigTlsFullFormIsParsed)
{
	config_t	config = load_config_ok("(endpoint \"ep\"\n  (tls (certificate \"/tmp/server.pem\")\n       (private-key \"/tmp/server.key\")\n       (ca-certificate \"/tmp/ca.pem\")\n       (handshake-timeout-ms 250)\n       (require-client-certificate off)\n       (min-version tls1.3)\n       (tls1-2-ciphers \"ECDHE-RSA-AES128-GCM-SHA256\")\n       (tls1-3-ciphersuites \"TLS_AES_128_GCM_SHA256\")))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), XPORT_TCP);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, CONFIG_DEFAULT_TLS_PORT);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.enabled);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.certificate, "/tmp/server.pem");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.private_key, "/tmp/server.key");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.ca_certificate, "/tmp/ca.pem");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.optional_client_certificate, true);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.min_version, ELK_TLS_1_3);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.handshake_timeout_ms, 250);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.ciphers_1_2, "ECDHE-RSA-AES128-GCM-SHA256");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.ciphersuites_1_3, "TLS_AES_128_GCM_SHA256");
}

TEST(ConfigTlsDefaultsAndExplicitPort)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\")\n             (ca-certificate \"ca.pem\")))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, CONFIG_DEFAULT_TLS_PORT);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.enabled);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.optional_client_certificate, false);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.min_version, ELK_TLS_1_2);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.handshake_timeout_ms,
		  ENDPOINT_DEFAULT_TLS_HANDSHAKE_TIMEOUT_MS);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.ciphers_1_2, NULL);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.ciphersuites_1_3, NULL);

	config = load_config_ok("(endpoint \"ep\" (port 1802)\n        (tls (certificate \"cert.pem\") (private-key \"key.pem\")\n             (require-client-certificate off)))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, 1802);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.ca_certificate, NULL);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.optional_client_certificate, true);
}

TEST(ConfigTlsOptions)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
	     "             (ca-certificate \"ca.pem\") "
	     "             (handshake-timeout-ms 250)))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.handshake_timeout_ms, 250);

	config = load_config_ok("(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
	     "             (ca-certificate \"ca.pem\") "
	     "             (handshake-timeout-ms 1)))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.handshake_timeout_ms, 1);

	config = load_config_ok("(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
	     "             (ca-certificate \"ca.pem\") "
	     "             (handshake-timeout-ms 86400000)))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.handshake_timeout_ms, 86400000);

	config = load_config_ok("(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") (require-client-certificate off) (min-version tls1.2))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.tls.min_version, ELK_TLS_1_2);

	char	path[ENDPOINT_TLS_PATH_MAX + 2];
	char	text[ENDPOINT_TLS_PATH_MAX + 160];

	memset(path, 'x', ENDPOINT_TLS_PATH_MAX);
	path[ENDPOINT_TLS_PATH_MAX] = '\0';
	snprintf(text, sizeof(text),
		 "(endpoint \"ep\" (tls (certificate \"%s\") (private-key \"key.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))", path);
	EXPECT_ERROR(text, "certificate path is too long");

	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "         (ca-certificate \"ca.pem\") "
		    "         (handshake-timeout-ms 0)))" DEV,
		  "between 1 and 86400000" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "         (ca-certificate \"ca.pem\") "
		    "         (handshake-timeout-ms 86400001)))" DEV,
		  "between 1 and 86400000" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "         (ca-certificate \"ca.pem\") "
		    "         (handshake-timeout-ms nope)))" DEV,
		  "whole number" },
		{ "(endpoint \"ep\" (handshake-timeout-ms 250)         (tls (certificate \"cert.pem\") (private-key \"key.pem\")         (ca-certificate \"ca.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "unknown option 'handshake-timeout-ms'" },
		{ "(endpoint \"ep\" (tls (private-key \"key.pem\") (ca-certificate \"ca.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "missing required option (certificate ...)" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (ca-certificate \"ca.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "missing required option (private-key ...)" },
		{ "(endpoint \"ep\" (tls (certificate \"\") (private-key \"key.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "certificate path must not be empty" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "ca-certificate is required" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(require-client-certificate on)))" DEV,
		  "ca-certificate is required" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(min-version tls1.1)))" DEV,
		  "expected one of: tls1.2, tls1.3" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(min-version \"tls1.3\")))" DEV,
		  "expected one of: tls1.2, tls1.3" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(require-client-certificate maybe)))" DEV,
		  "expected on or off" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(tls1-2-ciphers \"\")))" DEV,
		  "tls1-2-ciphers must not be empty" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(tls1-3-ciphersuites \"\")))" DEV,
		  "tls1-3-ciphersuites must not be empty" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(tls1-2-ciphers 7)))" DEV,
		  "expected text in double quotes" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(tls1-3-ciphersuites 7)))" DEV,
		  "expected text in double quotes" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") "
		    "(unknown 1)))" DEV,
		  "unknown option 'unknown'" },
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (certificate \"other.pem\") "
		    "(private-key \"key.pem\")))" DEV,
		  "option 'certificate' is given more than once" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}


TEST(ConfigTlsIsRejectedOutsideTcpMode)
{
	char	text[256];

	for (u32 i = 1; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		snprintf(text, sizeof(text), "(endpoint \"ep\" %s%s (tls))" DEV,
			 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option);
		EXPECT_ERROR(text, "not valid for transport");
	}
}
#else
TEST(ConfigTlsRejectedWithoutTlsSupport)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (tls (certificate \"cert.pem\") (private-key \"key.pem\") (ca-certificate \"ca.pem\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "built without TLS support" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (tls))" DEV, "built without TLS support" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}
#endif

TEST(ConfigSerialModesRejectReservedUnitIds)
{
	config_t		config = { 0 };
	char			err[256] = "";
	char			text[256];
	char			fragment[80];
	static const u32	ids[] = { 0, 248, 255 };

	for (u32 i = 1; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		for (u32 j = 0; j < ARRAY_COUNT(ids); j++)
		{
			snprintf(text, sizeof(text), "(endpoint \"ep\" %s%s) (device \"dev-%u\" (id (modbus %u)) (point \"holding-0\" (id (modbus (holding 0)))))",
				 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option, ids[j], ids[j]);
			ASSERT_FAILURE(ts_load_config_text(text, &config, err, sizeof(err)));
			snprintf(fragment, sizeof(fragment), "unit-id %u is not valid for RTU/ASCII", ids[j]);
			ASSERT_EQ(strstr(err, fragment) != NULL);
		}
	}
}

TEST(ConfigSerialModesAcceptUnitIdBoundaries)
{
	ts_loaded_t		config = { 0 };
	char			text[256];
	static const u32	ids[] = { 1, 247 };

	for (u32 i = 1; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		for (u32 j = 0; j < ARRAY_COUNT(ids); j++)
		{
			snprintf(text, sizeof(text), "(endpoint \"ep\" %s%s) (device \"dev-%u\" (id (modbus %u)) (point \"holding-0\" (id (modbus (holding 0)))))",
				 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option, ids[j], ids[j]);
			config = load_ok(text);
			ASSERT_EQ(config.devices[0]->unit_id, ids[j]);
		}
	}
}

TEST(ConfigTcpModeAcceptsFullUnitIdRange)
{
	config_t		config = { 0 };
	char			text[192];
	static const u32	ids[] = { 0, 255 };

	for (u32 i = 0; i < ARRAY_COUNT(ids); i++)
	{
		snprintf(text, sizeof(text), "(endpoint \"ep\") (device \"dev-%u\" (id (modbus %u)) (point \"holding-0\" (id (modbus (holding 0)))))", ids[i], ids[i]);
		config = load_config_ok(text);
		ts_loaded_t	loaded = load_ok(text);
		ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), XPORT_TCP);
		ASSERT_EQ(loaded.devices[0]->unit_id, ids[i]);
	}
}

TEST(ConfigServerOptionsRejectedPerMode)
{
	/* Presence alone is invalid here: even the default value is rejected. */

	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (modbus rtu (strict-t15 on)))" DEV, "strict-t15 is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (modbus rtu (strict-t15 off)))" DEV, "strict-t15 is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (modbus rtu (char-timing on)))" DEV, "char-timing is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (char-timing on))" DEV, "char-timing is not valid for transport ascii-pty" },
		{ "(endpoint \"ep\" (char-timing off))" DEV, "char-timing is not valid for transport tcp" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu (char-timing on)))" DEV, "char-timing needs (baud N) in the rtu-pty transport" },
		{ "(endpoint \"ep\" (modbus rtu) (parity none))" DEV, "parity is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (modbus rtu) (parity even))" DEV, "parity is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (modbus rtu) (stop-bits 1))" DEV, "stop-bits is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (modbus rtu) (stop-bits 2))" DEV, "stop-bits is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (broadcast-execute on))" DEV, "broadcast-execute is not valid for transport tcp" },
		{ "(endpoint \"ep\" (broadcast-execute off))" DEV, "broadcast-execute is not valid for transport tcp" },
		{ "(endpoint \"ep\" (baud 9600))" DEV, "baud is not valid for transport tcp" },
		{ "(endpoint \"ep\" (frame-gap-ms 20))" DEV, "frame-gap-ms is not valid for transport tcp" },
		{ "(endpoint \"ep\" (strict-t15 off))" DEV, "strict-t15 is not valid for transport tcp" },
		{ "(endpoint \"ep\" (parity none))" DEV, "parity is not valid for transport tcp" },
		{ "(endpoint \"ep\" (stop-bits 1))" DEV, "stop-bits is not valid for transport tcp" },
		{ "(endpoint \"ep\" (data-bits 7))" DEV, "data-bits is not valid for transport tcp" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (broadcast-execute on))" DEV,
		  "broadcast-execute is not valid for transport ascii-pty (ASCII never executes unit-0 broadcasts)" },
		{ "(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (broadcast-execute off)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "broadcast-execute is not valid for transport ascii-device (ASCII never executes unit-0 broadcasts)" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (frame-gap-ms 20))" DEV, "frame-gap-ms is not valid for transport ascii-pty" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (strict-t15 on))" DEV, "strict-t15 is not valid for transport ascii-pty" },
		{ "(endpoint \"ep\" (modbus ascii) (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (modbus ascii) (baud 9600))" DEV, "baud is not valid for transport ascii-tcp" },
		{ "(endpoint \"ep\" (modbus ascii) (frame-gap-ms 20))" DEV, "frame-gap-ms is not valid for transport ascii-tcp" },
		{ "(endpoint \"ep\" (modbus ascii) (strict-t15 on))" DEV, "strict-t15 is not valid for transport ascii-tcp" },
		{ "(endpoint \"ep\" (modbus ascii) (broadcast-execute on))" DEV,
		  "broadcast-execute is not valid for transport ascii-tcp" },
		{ "(endpoint \"ep\" (modbus ascii) (broadcast-execute off))" DEV,
		  "broadcast-execute is not valid for transport ascii-tcp (ASCII never executes unit-0 broadcasts)" },
		{ "(endpoint \"ep\" (modbus ascii) (data-bits 7))" DEV, "data-bits is not valid for transport ascii-tcp" },
		{ "(endpoint \"ep\" (modbus ascii) (parity even))" DEV, "parity is not valid for transport ascii-tcp" },
		{ "(endpoint \"ep\" (modbus ascii) (stop-bits 1))" DEV, "stop-bits is not valid for transport ascii-tcp" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigRtuTcpAcceptsListenAndTimingOptions)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (modbus rtu (baud 9600) (frame-gap-ms 20) (broadcast-execute on)) (port 1503) (address \"127.0.0.1\") (seed 4) (idle-timeout-ms 500)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, 1503);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.address, "127.0.0.1");
	ASSERT_EQ(config.endpoints[0].options.seed, 4);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.idle_timeout_ms, 500);
	ASSERT_EQ(config.endpoints[0].options.modbus.baud, 9600);
	ASSERT_EQ(config.endpoints[0].options.modbus.frame_gap_ms, 20);
	ASSERT_EQ(config.endpoints[0].options.modbus.broadcast_execute, true);
}

TEST(ConfigSerialModesRejectTcpListenOptions)
{
	char		text[256];
	char		fragment[80];
	static const char* const options[] = {
		"(port 1502)", "(address \"127.0.0.1\")", "(idle-timeout-ms 100)"
	};

	for (u32 i = 1; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		if (SERVER_MODES[i].transport == XPORT_RTU_TCP ||
		    SERVER_MODES[i].transport == XPORT_ASCII_TCP)
			continue;
		for (u32 j = 0; j < ARRAY_COUNT(options); j++)
		{
			snprintf(text, sizeof(text), "(endpoint \"ep\" %s%s %s)" DEV,
				 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option, options[j]);
			snprintf(fragment, sizeof(fragment), "is not valid for transport %s", SERVER_MODES[i].name);
			EXPECT_ERROR(text, fragment);
		}
	}
}

TEST(ConfigAsciiModeAcceptsLineSettings)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (link pty) (modbus ascii) (seed 3) (baud 115200)"
		     " (data-bits 7) (parity even) (stop-bits 1))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.baud, 115200);
	ASSERT_EQ(config.endpoints[0].options.seed, 3);
	ASSERT_EQ(config.endpoints[0].options.link.serial.data_bits, 7);
	ASSERT_EQ(config.endpoints[0].options.link.serial.parity, PARITY_EVEN);
	ASSERT_EQ(config.endpoints[0].options.link.serial.stop_bits, 1);

	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (data-bits 8)"
		     " (parity odd) (stop-bits 2))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.data_bits, 8);
	ASSERT_EQ(config.endpoints[0].options.link.serial.parity, PARITY_ODD);
	ASSERT_EQ(config.endpoints[0].options.link.serial.stop_bits, 2);
}

TEST(ConfigAsciiTcpAcceptsListenOptions)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (modbus ascii))" DEV);
	ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), XPORT_ASCII_TCP);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, ENDPOINT_DEFAULT_PORT);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.address, "127.0.0.1");

	config = load_config_ok("(endpoint \"ep\" (modbus ascii) (port 1503) (address \"::1\") (seed 4) (idle-timeout-ms 500)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.link.tcp.port, 1503);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.address, "::1");
	ASSERT_EQ(config.endpoints[0].options.seed, 4);
	ASSERT_EQ(config.endpoints[0].options.link.tcp.idle_timeout_ms, 500);
}

TEST(ConfigSerialModesAcceptSerialOptions)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (link pty) (modbus rtu (strict-t15 on)) (parity even) (stop-bits 2) (baud 9600)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.modbus.strict_t15, true);
	ASSERT_EQ(config.endpoints[0].options.link.serial.parity, PARITY_EVEN);
	ASSERT_EQ(config.endpoints[0].options.link.serial.stop_bits, 2);
	ASSERT_EQ(config.endpoints[0].options.link.serial.baud, 9600);
	ASSERT_EQ(config.endpoints[0].options.modbus.char_timing, false);
}

TEST(ConfigRs485AcceptedInDeviceModes)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (rs485 kernel) (rts-active low)"
		     " (rts-delay-before-us 1500) (rts-delay-after-us 100000))" DEV);

	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.mode, RS485_KERNEL);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_active_low, true);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_delay_before_us, 1500);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_delay_after_us, 100000);

	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (rs485 kernel) (rts-active high))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.mode, RS485_KERNEL);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_active_low, false);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_delay_before_us, 0);

	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (rs485 rts) (rts-delay-before-us 500))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.mode, RS485_RTS);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_delay_before_us, 500);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.set_rts == NULL);

	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (rs485 rts))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.mode, RS485_RTS);

	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (rs485 off))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.mode, RS485_OFF);
	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\"))" DEV);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.mode, RS485_OFF);
	ASSERT_EQ(config.endpoints[0].options.link.serial.rs485.rts_active_low, false);
}

TEST(ConfigRs485Errors)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (rs485 kernel))" DEV, "rs485 is not valid for transport rtu-pty" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii) (rs485 off))" DEV, "rs485 is not valid for transport ascii-pty" },
		{ "(endpoint \"ep\" (rs485 kernel))" DEV, "rs485 is not valid for transport tcp" },
		{ "(endpoint \"ep\" (modbus rtu) (rts-active low))" DEV, "rts-active is not valid for transport rtu-tcp" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (rts-delay-before-us 1))" DEV, "rts-delay-before-us is not valid for transport rtu-pty" },
		{ "(endpoint \"ep\" (link udp) (modbus ascii) (rts-delay-after-us 1))" DEV, "rts-delay-after-us is not valid for transport ascii-udp" },
		{ "(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (rs485 manual))" DEV, "expected one of: off, kernel, rts" },
		{ "(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (rts-active up))" DEV, "expected one of: high, low" },
		{ "(endpoint \"ep\" (link serial) (modbus rtu) (path \"/dev/ttyS0\") (rts-delay-before-us 100001))" DEV, "rts-delay-before-us" },
		{ "(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS0\") (rts-delay-after-us -1))" DEV, "rts-delay-after-us" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigCharTiming)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (link pty) (modbus rtu (char-timing on)) (baud 9600)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");

	ASSERT_EQ(config.endpoints[0].options.modbus.char_timing, true);
	/* A device takes its baud from the tty when the config has none. */
	config = load_config_ok("(endpoint \"ep\" (link serial) (modbus rtu (char-timing on)) (path \"/dev/ttyS0\")) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.modbus.char_timing, true);
}

TEST(ConfigNonFiniteStatic)
{
	ts_loaded_t	config = { 0 };
	u16		out[2] = { 0, 0 };
	u32		raw = 0;
	f32		real = 0;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type float32) (static +nan.0)) (point \"holding-2\" (id (modbus (holding 2))) (type float32) (static +inf.0)) (point \"holding-4\" (id (modbus (holding 4))) (type float32) (static -inf.0)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 2, out));
	raw = ((u32)out[0] << 16) | out[1];
	memcpy(&real, &raw, sizeof(real));
	ASSERT_EQ(isnan(real));
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 2, 2, out));
	ASSERT_EQ(out[0] == 0x7F80 && out[1] == 0x0000);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 4, 2, out));
	ASSERT_EQ(out[0] == 0xFF80 && out[1] == 0x0000);

	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u16) (static +nan.0)))", "only float32" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u16) (static +inf.0)))", "only float32" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type s32) (static -inf.0)))", "only float32" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

#define MACHINE_DEVICE(body) "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine " body "))"

#define RANDOM_MACHINE_DEVICE \
	"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))" \
	"  (machine m (initial idle)" \
	"    (state idle) (state done)" \
	"    (transition idle done (after-ms (random 1 86400000)))))"

/* Returns the initial random after-ms deadline relative to device start time. */
static u64
load_random_deadline(u32 seed, bool server_first, config_t* config, char* err, u32 err_size)
{
	char	text[512];
	char	server[64];
	u64	offset = 0;

	snprintf(server, sizeof(server), "(endpoint \"ep\" (seed %u))", seed);
	if (server_first)
		snprintf(text, sizeof(text), "%s %s", server, RANDOM_MACHINE_DEVICE);
	else
		snprintf(text, sizeof(text), "%s %s", RANDOM_MACHINE_DEVICE, server);
	ASSERT_SUCCESS(ts_load_config_text(text, config, err, err_size));
	ASSERT_EQ(config->endpoints[0].options.seed, seed);
	ASSERT_SUCCESS(config->device_count == 1 &&
		       config->devices[0]->machines != NULL &&
		       config->devices[0]->machines->count == 1);
	offset = config->devices[0]->machines->deadline[0][0] - config->devices[0]->start_ms;
	ASSERT_EQ(offset >= 1 && offset <= 86400000);
	return offset;
}

TEST(ConfigMachineLoadsCompiledDefinitionAndRuns)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev = NULL;
	const machine_def_t* def = NULL;
	u16		out[1] = { 0 };

	config = load_ok("(endpoint \"ep\" (seed 123)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)    (var n 5) (var flag #t)    (state idle (on-enter (set! (holding 0) n)))    (state done (on-enter (set! (holding 0) 42)))    (transition idle done (after-ms 10))))");

	dev = config.devices[0];
	ASSERT_EQ(dev->machines->count == 1 && dev->machines->seed == 123);
	def = &dev->machines->defs[0];
	ASSERT_EQ(strcmp(def->name, "m") == 0 && def->initial_state == 0);
	ASSERT_EQ(def->var_count == 2 && strcmp(def->vars[0].name, "n") == 0);
	ASSERT_EQ(def->vars[0].initial.n == 5 && def->vars[1].initial.b == true);
	ASSERT_EQ(def->state_count == 2 && def->transition_count == 1);
	ASSERT_EQ(def->transitions[0].from == 0 && def->transitions[0].to == 1);
	ASSERT_EQ(def->transitions[0].after_kind, AFTER_LITERAL);
	ASSERT_EQ(def->transitions[0].after_literal_ms, 10);

	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 0, 1, out));
	ASSERT_EQ(out[0], 5);
	device_tick(dev, dev->start_ms + 20);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 0, 1, out));
	ASSERT_EQ(out[0], 42);
}

TEST(ConfigMachineStorageIsLazyPerDevice)
{
	ts_loaded_t	config = load_ok("(endpoint \"ep\" (seed 1)) (device \"plain\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))) (device \"driven\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)    (state idle (on-tick (set! (holding 0) 7)))))");

	ASSERT_EQ(config.device_count, 2);
	ASSERT_EQ(config.devices[0]->name, "plain");
	ASSERT_EQ(config.devices[0]->machines, NULL);
	ASSERT_EQ(config.devices[1]->name, "driven");
	ASSERT_SUCCESS(config.devices[1]->machines != NULL);
	ASSERT_EQ(config.devices[1]->machines->count, 1);
}

TEST(ConfigMachineSeedIgnoresServerFormOrder)
{
	config_t first = { 0 };
	config_t last  = { 0 };
	config_t other = { 0 };
	char	err[256] = "";
	u64	first_offset = 0;
	u64	last_offset  = 0;
	u64	other_offset = 0;

	first_offset = load_random_deadline(5, true, &first, err, sizeof(err));
	last_offset  = load_random_deadline(5, false, &last, err, sizeof(err));
	other_offset = load_random_deadline(6, false, &other, err, sizeof(err));

	ASSERT_EQ(first_offset, last_offset);
	ASSERT_EQ(first_offset != other_offset);
}

TEST(ConfigMachineDeferredErrorKeepsFormTextWithServerLast)
{
	EXPECT_ERROR(
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)  (state idle (on-enter (when (< (holding 5) 1) (set! (holding 0) 2)))))) (endpoint \"ep\" (seed 5))",
		"(holding 5): machine 'm', state 'idle': point read must name the first address of a configured point");
}

TEST(ConfigMachineResolvesForwardPointsAndNestedGuards)
{
	ts_loaded_t	config = { 0 };
	u16		out[1] = { 0 };

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (machine m (initial idle)    (var n 0)    (state idle      (on-tick (when #t (set! n 3) (when #f (set! n 9))                 (set! (holding 0) n))))) (point \"holding-0\" (id (modbus (holding 0)))))");

	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 1, out));
	ASSERT_EQ(out[0], 0);
	device_tick(config.devices[0], config.devices[0]->start_ms);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 1, out));
	ASSERT_EQ(out[0], 3); /* the nested false guard did not run */
}

TEST(ConfigMachineRejects)
{
	static const struct cfg_case cases[] = {
		{ MACHINE_DEVICE("m (initial idle) (bogus) (state idle)"), "unknown machine form" },
		{ MACHINE_DEVICE("M (initial idle) (state idle)"), "bad machine name" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)) (machine m (initial idle) (state idle)))",
		  "defined more than once" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0) (var n 1) (state idle)"), "duplicate variable name" },
		{ MACHINE_DEVICE("m (initial idle) (state idle) (state idle)"), "duplicate state name" },
		{ MACHINE_DEVICE("m (initial idle) (state idle (on-tick) (on-tick))"), "given more than once" },
		{ MACHINE_DEVICE("m (initial missing) (state idle)"), "unknown initial state" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle missing (after-ms 1))"),
		  "unknown initial or transition state" },
		{ MACHINE_DEVICE("m (initial idle)"), "(machine m (initial idle)): machine has no states" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (bogus))"),
		  "unknown transition trigger" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle)"),
		  "state 'idle', (transition idle): expected (transition FROM TO TRIGGER ...)" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (+ #t 1))))"),
		  "operands must be numbers" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when (< #t #f) (set! n 1))))"),
		  "operands must be numbers" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when (= #t 0) (set! n 1))))"),
		  "equality operands must have the same type" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when (and #t 1) (set! n 1))))"),
		  "logical operands must be booleans" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when (not 1) (set! n 1))))"),
		  "NOT operand must be a boolean" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (if 1 2 3))))"),
		  "IF condition must be a boolean" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (if #t 1 #f))))"),
		  "IF branches must have the same type" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n #t)))"),
		  "assignment value has the wrong type" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0)))) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)  (state idle (on-enter (set! (coil 0) 1)))))",
		  "assignment value has the wrong type" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when 1 (set! n 2))))"),
		  "condition must be a boolean" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when (set! n 1) (set! n 2))))"),
		  "statement form used as expression" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-tick (+ n 1)))"),
		  "expression form used as statement" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (foo))))"),
		  "unknown expression form" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (+ 1))))"),
		  "expected exactly two operands" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (now-ms 1))))"),
		  "expected (now-ms) with no operands" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (not))))"),
		  "expected exactly one operand" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (if #t 1))))"),
		  "expected (if CONDITION THEN ELSE)" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (when (and #t) (set! n 1))))"),
		  "expected at least two operands" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)  (state idle (on-enter (when (< (holding 5) 1) (set! (holding 0) 2))))))",
		  "(holding 5)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u32)) (machine m (initial idle)  (state idle (on-enter (set! (holding 1) 3)))))",
		  "not the first address of a configured point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 10) (every-ms 100))) (machine m (initial idle)  (state idle (on-enter (set! (holding 0) 3)))))",
		  "(holding 0): machine 'm', state 'idle': machine cannot drive a ramp or modeled point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine a (initial idle)  (state idle (on-enter (set! (holding 0) 1)))) (machine b (initial idle)  (state idle (on-enter (set! (holding 0) 2)))))",
		  "(holding 0): machine 'b', state 'idle': point holding 0 is already driven by another machine" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine a (initial idle)  (state idle (on-enter (set! (holding 0) (holding 0)))))) (device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0)))) (machine b (initial running)  (state running (on-enter (set! (holding 0) (holding 8))))))",
		  "(holding 8)" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (after-ms 0))"),
		  "(after-ms 0): after-ms must be between 1 and 86400000" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (after-ms 86400001))"),
		  "(after-ms 86400001): after-ms must be between 1 and 86400000" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (after-ms (random 1 2.5)))"),
		  "random bounds must be whole numbers" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (after-ms (random 10 5)))"),
		  "MIN must not be greater than MAX" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle)"),
		  "(transition idle idle): transition has no trigger" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (when #t) (when #f))"),
		  "duplicate (when ...) trigger" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (after-ms 1) (after-ms 2))"),
		  "duplicate (after-ms ...) trigger" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-1\" (id (modbus (holding 1)))) (machine m (initial idle) (state idle) (state-register (holding 1))))",
		  "state-register must immediately follow" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-1\" (id (modbus (holding 1)))) (machine m (initial idle) (state-register (holding 1))  (state idle (on-enter (set! (holding 1) 1)))))",
		  "state register cannot name a point driven by a machine" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-1\" (id (modbus (holding 1)))) (machine m (initial idle) (on-write (holding 1) (set! (holding 0) 1))  (state idle)))",
		  "on-write must follow states and precede transitions" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"holding-1\" (id (modbus (holding 1)))) (machine m (initial idle) (state idle)  (on-write (holding 1) (set! (holding 0) 1))  (on-write (holding 1) (set! (holding 0) 2))))",
		  "on-write is given more than once for the same point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"holding-1\" (id (modbus (holding 1)))) (machine m (initial idle)  (state idle (on-enter (set! (holding 1) 1)))  (on-write (holding 1) (set! (holding 0) 2))))",
		  "on-write cannot watch a machine-driven point" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind delay) (delay-ms 10))"
		    "               (fault (kind delay) (delay-ms 20)))"),
		  "state 'idle' already has a (fault (kind delay)" },
		{ "(endpoint \"ep\" (link pty) (modbus ascii)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)   (state idle (fault (kind disconnect) (percent 100)))))",
		  "(fault (kind disconnect)) is not valid for transport ascii-pty" },
		{ "(endpoint \"ep\" (link pty) (modbus rtu)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)   (state idle) (state bad (fault (kind disconnect) (percent 100)))))",
		  "(fault (kind disconnect)) is not valid for transport rtu-pty" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (var n 0) (state-register (holding 0))  (state idle)))",
		  "state-register must immediately follow" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state-register (holding 0))  (state-register (holding 0)) (state idle)))",
		  "state-register must immediately follow" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0)))) (machine m (initial idle) (state-register (coil 0)) (state idle)))",
		  "state register must name a holding or input point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u32)) (machine m (initial idle) (state-register (holding 1)) (state idle)))",
		  "state register must name the first address of a configured point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (ramp (from 0) (to 10) (every-ms 100))) (machine m (initial idle) (state-register (holding 0)) (state idle)))",
		  "state register cannot name a ramp or modeled point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state-register (holding 0))  (state idle) (state done (on-enter (set! (holding 0) 1)))))",
		  "state register cannot name a point driven by a machine" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine a (initial idle) (state-register (holding 0)) (state idle)) (machine b (initial idle) (state-register (holding 0)) (state idle)))",
		  "state register point is already used by another machine" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"holding-1\" (id (modbus (holding 1)))) (machine m (initial idle) (state-register (holding 1))  (state idle) (on-write (holding 1) (set! (holding 0) 1))))",
		  "on-write cannot watch a machine-driven point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)  (on-write (holding 0) (set! (holding 0) 1)) (state idle)))",
		  "on-write must follow states and precede transitions" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)  (transition idle idle (after-ms 1))  (on-write (holding 0) (set! (holding 0) 1))))",
		  "on-write must follow states and precede transitions" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)  (on-write (holding 0) (set! (holding 0) 1)) (state done)))",
		  "state must precede on-write handlers" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)  (on-write (holding 1) (set! (holding 0) 1))))",
		  "on-write target must name the first address of a configured point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u32)) (machine m (initial idle) (state idle)  (on-write (holding 1) (set! (holding 0) 1))))",
		  "on-write target must name the first address of a configured point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)  (on-write (holding 0))))",
		  "expected (on-write POINT STATEMENT ...)" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind delay) (percent 100)))"),
		  "missing required option (delay-ms ...)" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind drop) (code 2)))"),
		  "code is only valid for kind error" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind drop) (delay-ms 10)))"),
		  "delay-ms is only valid for kind delay" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind error) (code 9)))"),
		  "code 9 is reserved" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind drop) (percent 101)))"),
		  "must be between 0 and 100" },
		{ MACHINE_DEVICE("m (initial idle)"
		    " (state idle (fault (kind bogus) (percent 10)))"),
		  "expected one of: delay, drop, error, corrupt, disconnect" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

typedef struct expr_case_t expr_case_t;
struct expr_case_t
{
	const char*	expr;
	expr_kind_t	kind;
	val_type_t	type;
	u16		nodes;
};

static bool
load_expr_case(const expr_case_t* ec, ts_loaded_t* config, char* err, u32 err_size)
{
	char text[512];

	snprintf(text, sizeof(text),
		 "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0)))) (point \"discrete-0\" (id (modbus (discrete 0)))) (point \"input-0\" (id (modbus (input 0)))) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (var n 0) (var b #f)  (state idle (on-enter (set! %s %s)))))",
		 ec->type == VAL_NUM ? "n" : "b", ec->expr);
	return ts_load_devices(text, config, err, err_size);
}

TEST(ConfigMachineExpressionHeadsCompileFromTable)
{
	static const expr_case_t CASES[] = {
		{ "(coil 0)",       EXPR_POINT,      VAL_BOOL, 1 },
		{ "(discrete 0)",   EXPR_POINT,      VAL_BOOL, 1 },
		{ "(input 0)",      EXPR_POINT,      VAL_NUM,  1 },
		{ "(holding 0)",    EXPR_POINT,      VAL_NUM,  1 },
		{ "(now-ms)",       EXPR_NOW_MS,     VAL_NUM,  1 },
		{ "(elapsed-ms)",   EXPR_ELAPSED_MS, VAL_NUM,  1 },
		{ "(+ 1 2)",        EXPR_ADD,        VAL_NUM,  3 },
		{ "(- 1 2)",        EXPR_SUB,        VAL_NUM,  3 },
		{ "(* 1 2)",        EXPR_MUL,        VAL_NUM,  3 },
		{ "(/ 1 2)",        EXPR_DIV,        VAL_NUM,  3 },
		{ "(min 1 2)",      EXPR_MIN,        VAL_NUM,  3 },
		{ "(max 1 2)",      EXPR_MAX,        VAL_NUM,  3 },
		{ "(< 1 2)",        EXPR_LT,         VAL_BOOL, 3 },
		{ "(mod 7 3)",      EXPR_MOD,        VAL_NUM,  3 },
		{ "(abs -1)",       EXPR_ABS,        VAL_NUM,  2 },
		{ "(floor 1.5)",    EXPR_FLOOR,      VAL_NUM,  2 },
		{ "(round 1.5)",    EXPR_ROUND,      VAL_NUM,  2 },
		{ "(truncate 1.5)", EXPR_TRUNCATE,   VAL_NUM,  2 },
		{ "(bit-and 6 3)",  EXPR_BIT_AND,    VAL_NUM,  3 },
		{ "(bit-or 6 3)",   EXPR_BIT_OR,     VAL_NUM,  3 },
		{ "(bit-xor 6 3)",  EXPR_BIT_XOR,    VAL_NUM,  3 },
		{ "(shift 1 3)",    EXPR_SHIFT,      VAL_NUM,  3 },
		{ "(bit-set? 5 2)", EXPR_BIT_SET,    VAL_BOOL, 3 },
		{ "(<= 1 2)",       EXPR_LE,         VAL_BOOL, 3 },
		{ "(> 1 2)",        EXPR_GT,         VAL_BOOL, 3 },
		{ "(>= 1 2)",       EXPR_GE,         VAL_BOOL, 3 },
		{ "(= 1 2)",        EXPR_EQ,         VAL_BOOL, 3 },
		{ "(and #t #f)",    EXPR_AND,        VAL_BOOL, 3 },
		{ "(or #t #f)",     EXPR_OR,         VAL_BOOL, 3 },
		{ "(not #f)",       EXPR_NOT,        VAL_BOOL, 2 },
		{ "(if #t 1 2)",    EXPR_IF,         VAL_NUM,  4 },
	};

	for (u32 i = 0; i < ARRAY_COUNT(CASES); i++)
	{
		ts_loaded_t		config = { 0 };
		char			err[256] = "";
		const machine_def_t*	def = NULL;

		ASSERT_SUCCESS(load_expr_case(&CASES[i], &config, err, sizeof(err)));
		ASSERT_SUCCESS(config.device_count == 1 &&
			       config.devices[0]->machines != NULL &&
			       config.devices[0]->machines->count == 1);
		def = &config.devices[0]->machines->defs[0];
		ASSERT_EQ(def->node_count, CASES[i].nodes);
		ASSERT_EQ(def->nodes[def->node_count - 1].kind, CASES[i].kind);
	}
}

/* Compiles `(set! (holding 0) EXPR)` after a sentinel write of 7 and returns holding 0 after one tick. */
static u16
run_holding_expr(const char* expr)
{
	char		text[512];
	ts_loaded_t	config;
	u16		out[1] = { 0 };

	snprintf(text, sizeof(text),
		 "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle (on-enter (set! (holding 0) 7) (set! (holding 0) %s)))))", expr);
	config = load_ok(text);
	device_tick(config.devices[0], config.devices[0]->start_ms);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 1, out));
	return out[0];
}

TEST(ConfigMachineNumberOperatorsEvaluate)
{
	static const struct { const char* expr; u16 want; } CASES[] = {
		{ "(mod 7 3)", 1 },
		{ "(mod 20 5)", 0 },
		{ "(+ 10 (mod -1 3))", 12 },		/* floored: sign of the divisor */
		{ "(+ 10 (mod 1 -3))", 8 },
		{ "(+ 10 (mod -7 -3))", 9 },
		{ "(abs -5)", 5 },
		{ "(floor 2.9)", 2 },
		{ "(+ 10 (floor -2.1))", 7 },
		{ "(round 2.5)", 2 },			/* half to even */
		{ "(round 3.5)", 4 },
		{ "(round 2.6)", 3 },
		{ "(+ 10 (round -2.5))", 8 },
		{ "(truncate 2.9)", 2 },
		{ "(+ 10 (truncate -2.9))", 8 },
		{ "(bit-and 12 10)", 8 },
		{ "(bit-or 12 10)", 14 },
		{ "(bit-xor 12 10)", 6 },
		{ "(shift 3 4)", 48 },
		{ "(shift 48 -4)", 3 },
		{ "(shift 1 -1)", 0 },
		{ "(shift 0 53)", 0 },
		{ "(if (bit-set? 5 2) 1 2)", 1 },
		{ "(if (bit-set? 5 1) 1 2)", 2 },
		{ "(if (bit-set? 5 52) 1 2)", 2 },
		/* failures leave the earlier value of 7 in place */
		{ "(mod 5 0)", 7 },
		{ "(bit-and 1.5 3)", 7 },
		{ "(bit-or -1 3)", 7 },
		{ "(bit-xor 3 9007199254740992)", 7 },
		{ "(shift 1 53)", 7 },
		{ "(shift 4503599627370496 1)", 7 },
		{ "(shift 1 54)", 7 },
		{ "(shift 1 0.5)", 7 },
		{ "(if (bit-set? 5 53) 1 2)", 7 },
		{ "(if (bit-set? 5 -1) 1 2)", 7 },
	};

	for (u32 i = 0; i < ARRAY_COUNT(CASES); i++)
		ASSERT_EQ(run_holding_expr(CASES[i].expr), CASES[i].want);
}

TEST(ConfigMachineNumberOperatorsRejectBadOperands)
{
	static const struct cfg_case cases[] = {
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (mod 1))))"),
		  "expected exactly two operands" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (abs 1 2))))"),
		  "expected exactly one operand" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (floor #t))))"),
		  "operand must be a number" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (bit-and 1 #t))))"),
		  "operands must be numbers" },
		{ MACHINE_DEVICE("m (initial idle) (var n 0)"
		    " (state idle (on-enter (set! n (bit-set? 1 2))))"),
		  "assignment value has the wrong type" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigMachineRejectsLimitViolations)
{
	char	text[16384];

#define M_HEAD "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)"
	EXPECT_ERROR(gen_text(text, sizeof(text), M_HEAD, " (var v@ 0)", MACHINE_MAX_VARS + 1, " (state idle)))"),
		     "MACHINE_MAX_VARS exceeded");
	EXPECT_ERROR(gen_text(text, sizeof(text), M_HEAD, " (state s@)", MACHINE_MAX_STATES + 1, "))"),
		     "MACHINE_MAX_STATES exceeded");
	EXPECT_ERROR(gen_text(text, sizeof(text), M_HEAD " (state idle)", " (transition idle idle (after-ms 1))",
			      MACHINE_MAX_TRANSITIONS + 1, "))"),
		     "MACHINE_MAX_TRANSITIONS exceeded");
	EXPECT_ERROR(gen_text(text, sizeof(text), M_HEAD " (var n 0) (state idle (on-enter", " (set! n 1)",
			      MACHINE_MAX_STATEMENTS + 1, "))))"),
		     "MACHINE_MAX_STATEMENTS exceeded");
	EXPECT_ERROR(gen_text(text, sizeof(text), M_HEAD " (var n 0) (state idle (on-enter",
			      " (set! n (+ (+ (+ 1 2) 3) 4))", 120, "))))"),
		     "MACHINE_MAX_EXPR_NODES exceeded");
#undef M_HEAD
	EXPECT_ERROR(gen_text(text, sizeof(text), "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))))",
			      " (machine m@ (initial idle) (state idle (on-enter (set! (holding 0) 1))))",
			      MACHINE_MAX_MACHINES + 1, ")"),
		     "(machine m8 (initial idle) (state idle (on-enter (set! (holding 0) 1)))): "
		     "too many machines on one device (max 8)");
}

TEST(ConfigMachinePhase2Loads)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev = NULL;
	const machine_def_t* def = NULL;
	fault_set_t	effective = { 0 };
	u16		word = 3;
	u16		out = 0;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"holding-1\" (id (modbus (holding 1)))) (point \"holding-2\" (id (modbus (holding 2)))) (machine m (initial idle)  (state-register (holding 1))  (state idle (fault (kind drop) (percent 100)))  (state done (fault (kind error) (code 4)))  (on-write (holding 2) (set! (holding 0) 9))  (transition idle done (after-ms 100))))");
	dev = config.devices[0];
	def = &dev->machines->defs[0];
	ASSERT_EQ(def->has_state_register);
	ASSERT_EQ(def->state_register_space == SPACE_HOLDING &&
		  def->state_register_address == 1);
	ASSERT_EQ(def->write_handler_count, 1);
	ASSERT_EQ(def->write_handlers[0].space == SPACE_HOLDING &&
		  def->write_handlers[0].address == 2);
	ASSERT_EQ(def->states[0].faults.present, FAULT_BIT(FAULT_DROP));
	ASSERT_EQ(def->states[0].faults.by_kind[FAULT_DROP].percent, 100);
	ASSERT_EQ(def->states[1].faults.present, FAULT_BIT(FAULT_ERROR));
	ASSERT_EQ(def->states[1].faults.by_kind[FAULT_ERROR].error_code, 4);
	ASSERT_EQ(def->states[1].faults.by_kind[FAULT_ERROR].percent, 100);
	ASSERT_EQ(dev->points[1].kind, POINT_MACHINE);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 1, 1, &out));
	ASSERT_EQ(out, 0);
	effective = device_effective_faults(dev);
	ASSERT_EQ(effective.present, FAULT_BIT(FAULT_DROP));
	ASSERT_EQ(effective.by_kind[FAULT_DROP].percent, 100);

	ASSERT_SUCCESS(device_write(dev, SPACE_HOLDING, 2, 1, &word));
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 0, 1, &out));
	ASSERT_EQ(out, 9);
	ASSERT_EQ(dev->machines->current[0], 0); /* on-write does not fire transitions */

	device_tick(dev, dev->start_ms + 100);
	ASSERT_EQ(dev->machines->current[0], 1);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 1, 1, &out));
	ASSERT_EQ(out, 1);
	effective = device_effective_faults(dev);
	ASSERT_EQ(effective.present, FAULT_BIT(FAULT_ERROR));
	ASSERT_EQ(effective.by_kind[FAULT_ERROR].error_code, 4);
}

TEST(ConfigMachineInputStateRegisterLoads)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev = NULL;
	u16		out = 0;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"input-3\" (id (modbus (input 3)))) (machine m (initial idle) (state-register (input 3))  (state idle) (state done)  (transition idle done (after-ms 5))))");
	dev = config.devices[0];
	ASSERT_EQ(dev->machines->defs[0].state_register_space, SPACE_INPUT);
	ASSERT_EQ(dev->machines->defs[0].state_register_address, 3);
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 3, 1, &out));
	ASSERT_EQ(out, 0);
	device_tick(dev, dev->start_ms + 5);
	ASSERT_EQ(dev->machines->current[0], 1);
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 3, 1, &out));
	ASSERT_EQ(out, 1);
}

TEST(ConfigMachinePhase2Ordering)
{
	static const struct cfg_case cases[] = {
		{ MACHINE_DEVICE("m (state idle)"), "expected (initial STATE)" },
		{ MACHINE_DEVICE("m (initial idle) (state idle) (var n 0)"),
		  "var must precede states and transitions" },
		{ MACHINE_DEVICE("m (initial idle) (state idle)"
		    " (transition idle idle (after-ms 1)) (state done)"),
		  "state must precede transitions" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigMachineAcceptsTcpLikeDisconnectOverlay)
{
	static const char* const MODES[] = { "tcp", "rtu-tcp", "ascii-tcp" };
	ts_loaded_t	config = { 0 };
	char		text[256] = "";

	for (u32 i = 0; i < ARRAY_COUNT(MODES); i++)
	{
		snprintf(text, sizeof(text),
			 "(endpoint \"ep\" %s) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle)   (state idle (fault (kind disconnect) (percent 100)))))",
			 ts_transport_forms(MODES[i]));
		config = load_ok(text);
		ASSERT_EQ(device_machine_fault_present(config.devices[0], FAULT_DISCONNECT));
	}
}

/* The three datagram modes share their option and fault rules; '@' in the rows is the mode name. */
TEST(ConfigDatagramModes)
{
	static const struct {
		const char*	name;
		transport_t	transport;
		u32		first_unit;
		u32		last_unit;
		const char*	extra_option;	/* accepted only by rtu-udp */
	} modes[] = {
		{ "udp",       XPORT_UDP,       0, 255, "" },
		{ "ascii-udp", XPORT_ASCII_UDP, 1, 247, "" },
		{ "rtu-udp",   XPORT_RTU_UDP,   1, 247, " (broadcast-execute on)" },
	};
	static const struct cfg_case common[] = {
		{ "(endpoint \"ep\" (transport @) (idle-timeout-ms 100))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (baud 9600))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (frame-gap-ms 20))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (strict-t15 on))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (strict-t15 off))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (char-timing on))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (parity none))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (stop-bits 1))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (data-bits 8))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (tls))" DEV, WITH_TLS ? "is not valid for transport @" : "built without TLS support" },
		{ "(endpoint \"ep\" (transport @) (path \"/dev/ttyS0\"))" DEV, "(path ...) is only valid" },
		{ "(endpoint \"ep\" (transport @) (address \"bad host!\"))" DEV, "or a host name" },
		{ "(endpoint \"ep\" (transport @)) (device \"dev-1\" (id (modbus 1)) (fault (kind disconnect)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "(fault (kind disconnect)) is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind drop) (percent 5)) (fault (kind delay) (delay-ms 10)) (fault (kind error) (code 6) (percent 5)) (fault (kind corrupt) (mode register)) (fault (kind restart) (percent 1)) (fault (kind sensor-disconnect) (percent 1)))",
		  NULL },
	};
	static const struct cfg_case no_broadcast[] = {
		{ "(endpoint \"ep\" (transport @) (broadcast-execute on))" DEV, "is not valid for transport @" },
		{ "(endpoint \"ep\" (transport @) (broadcast-execute off))" DEV, "is not valid for transport @" },
	};
	static const struct cfg_case serial_units[] = {
		{ "(endpoint \"ep\" (transport @)) (device \"dev-0\" (id (modbus 0)) (point \"holding-0\" (id (modbus (holding 0)))))", "is not valid for RTU/ASCII" },
		{ "(endpoint \"ep\" (transport @)) (device \"dev-248\" (id (modbus 248)) (point \"holding-0\" (id (modbus (holding 0)))))", "is not valid for RTU/ASCII" },
		{ "(endpoint \"ep\" (transport @)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind corrupt) (mode checksum)))", NULL },
		{ "(endpoint \"ep\" (transport @)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind drop) (percent 5)) (fault (kind delay) (delay-ms 10)) (fault (kind error) (code 6) (percent 5)) (fault (kind corrupt) (mode checksum)) (fault (kind restart) (percent 1)) (fault (kind sensor-disconnect) (percent 1)))",
		  NULL },
	};
	static const struct cfg_case udp_checksum[] = {
		{ "(endpoint \"ep\" (transport @)) (device \"dev-1\" (id (modbus 1)) (fault (kind corrupt) (mode checksum)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "checksum is not valid for transport @" },
	};
	char	text[1024];

	for (u32 m = 0; m < ARRAY_COUNT(modes); m++)
	{
		bool		udp = modes[m].transport == XPORT_UDP;
		config_t	config;

		snprintf(text, sizeof(text), "(endpoint \"ep\" %s)" DEV, ts_transport_forms(modes[m].name));
		config = load_config_ok(text);
		ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing), modes[m].transport);
		ASSERT_EQ(config.endpoints[0].options.link.tcp.port, 1502);
		ASSERT_EQ(config.endpoints[0].options.link.tcp.address, "127.0.0.1");
		ASSERT_EQ(config.endpoints[0].options.modbus.broadcast_execute, false);

		snprintf(text, sizeof(text),
			 "(endpoint \"ep\" %s (port 1503) (address \"::1\") (seed 9)) (device \"dev-%u\" (id (modbus %u)) (point \"holding-0\" (id (modbus (holding 0))))) (device \"dev-%u\" (id (modbus %u)) (point \"holding-0\" (id (modbus (holding 0)))))",
			 ts_endpoint_text(modes[m].name, modes[m].extra_option), modes[m].first_unit, modes[m].first_unit, modes[m].last_unit, modes[m].last_unit);
		config = load_config_ok(text);
		ts_loaded_t	loaded = load_ok(text);
		ASSERT_EQ(transport_of(config.endpoints[0].options.link.kind, config.endpoints[0].options.framing) == modes[m].transport && config.endpoints[0].options.link.tcp.port == 1503 && config.endpoints[0].options.seed == 9);
		ASSERT_EQ(config.endpoints[0].options.link.tcp.address, "::1");
		ASSERT_EQ(loaded.device_count, 2);
		ASSERT_EQ(config.endpoints[0].options.modbus.broadcast_execute, (modes[m].extra_option[0] != '\0'));

		run_mode_cases(modes[m].name, common, ARRAY_COUNT(common));
		if (modes[m].transport != XPORT_RTU_UDP)
			run_mode_cases(modes[m].name, no_broadcast, ARRAY_COUNT(no_broadcast));
		if (udp)
			run_mode_cases(modes[m].name, udp_checksum, ARRAY_COUNT(udp_checksum));
		else
			run_mode_cases(modes[m].name, serial_units, ARRAY_COUNT(serial_units));
	}
}

TEST(ConfigHttpEndpointDefaultsAndAllModes)
{
	config_t	config = load_config_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.http_address == NULL);
	config = load_config_ok("(endpoint \"ep\" (http))" DEV);
	ASSERT_EQ((config.endpoints[0].options.http_address != NULL) && config.endpoints[0].options.http_port == 9102);
	ASSERT_EQ(config.endpoints[0].options.http_address, "127.0.0.1");
	ASSERT_EQ(!config.endpoints[0].options.http_control);
	config = load_config_ok("(endpoint \"ep\" (http (control on)))" DEV);
	ASSERT_EQ((config.endpoints[0].options.http_address != NULL) && config.endpoints[0].options.http_control);
	config = load_config_ok("(endpoint \"ep\" (http (control off)))" DEV);
	ASSERT_EQ((config.endpoints[0].options.http_address != NULL) && !config.endpoints[0].options.http_control);
	config = load_config_ok("(endpoint \"ep\" (link pty) (modbus rtu) (http (port 9200) (address \"::\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ((config.endpoints[0].options.http_address != NULL) && config.endpoints[0].options.http_port == 9200 && strcmp(config.endpoints[0].options.http_address, "::") == 0);
	/* Different protocols may share a number. */
	config = load_config_ok("(endpoint \"ep\" (link udp) (port 9102) (http))" DEV);
}

TEST(ConfigHttpEndpointRejectsBadValues)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (http (port 0)))" DEV, "port" },
		{ "(endpoint \"ep\" (http (address \"bad host!\")))" DEV,
		  "http: address 'bad host!' is not an IPv4 or IPv6 address or a host name" },
		{ "(endpoint \"ep\" (http (control maybe)))" DEV, "control" },
		{ "(endpoint \"ep\" (http (control 2)))" DEV, "control" },
		{ "(endpoint \"ep\" (http (path \"/x\")))" DEV, "path" },
		{ "(endpoint \"ep\" (port 1502) (http (port 1502)))" DEV,
		  "http: port 1502 is already the Modbus endpoint port" },
		{ "(endpoint \"ep\" (modbus rtu) (port 9102) (http))" DEV,
		  "http: port 9102 is already the Modbus endpoint port" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigRemovedKeysAreUnknownOptions)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (bind \"127.0.0.1\"))" DEV, "endpoint: unknown option 'bind'" },
		{ "(endpoint \"ep\" (http (bind \"127.0.0.1\")))" DEV, "http: unknown option 'bind'" },
		{ "(remote \"plc\" (host \"127.0.0.1\") (port 502))" DEV, "remote: unknown option 'host'" },
		{ "(endpoint \"ep\") (device \"d\" (id (modbus 1)) (point \"p\" (modbus (holding 0)) (access read-only)))",
		  "point: unknown option 'modbus'" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigHttpUiAndAllowedHosts)
{
	config_t	config = load_config_ok("(endpoint \"ep\" (http))" DEV);
	ASSERT_EQ(!config.endpoints[0].options.http_ui && config.endpoints[0].options.http_allowed_hosts == NULL);
	config = load_config_ok("(endpoint \"ep\" (http (ui on)))" DEV);
	ASSERT_EQ(config.endpoints[0].options.http_ui && config.endpoints[0].options.http_control);	/* the UI needs the control API */
	config = load_config_ok("(endpoint \"ep\" (http (ui off) (control off)))" DEV);
	ASSERT_EQ(!config.endpoints[0].options.http_ui && !config.endpoints[0].options.http_control);
	config = load_config_ok("(endpoint \"ep\" (http (allowed-host \"sim.lab\") (allowed-host \"elk-1\"))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(config.endpoints[0].options.http_allowed_hosts, "sim.lab,elk-1");
	config = load_config_ok("(endpoint \"ep\" (http (allowed-host \"a\") (allowed-host \"b\") (allowed-host \"c\")"
		     " (allowed-host \"d\") (allowed-host \"e\") (allowed-host \"f\") (allowed-host \"g\")"
		     " (allowed-host \"h\")))" DEV);
	ASSERT_EQ(config.endpoints[0].options.http_allowed_hosts, "a,b,c,d,e,f,g,h");
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (http (allowed-host \"a\") (allowed-host \"b\") (allowed-host \"c\")"
		    " (allowed-host \"d\") (allowed-host \"e\") (allowed-host \"f\") (allowed-host \"g\")"
		    " (allowed-host \"h\") (allowed-host \"i\")))" DEV,
		  "at most 8 allowed-host names" },
		{ "(endpoint \"ep\" (http (allowed-host \"\")))" DEV, "allowed-host" },
		{ "(endpoint \"ep\" (http (allowed-host \"a:80\")))" DEV, "allowed-host" },
		{ "(endpoint \"ep\" (http (allowed-host a)))" DEV, "allowed-host" },
		{ "(endpoint \"ep\" (http (ui on) (ui off)))" DEV, "more than once" },
		{ "(endpoint \"ep\" (http (ui maybe)))" DEV, "ui" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigTui)
{
	config_t config = load_config_ok(DEV);

	ASSERT_EQ(config.tui_ms, 0);
	config = load_config_ok("(tui 250)" DEV);
	ASSERT_EQ(config.tui_ms, 250);
	config = load_config_ok("(tui 10)" DEV);
	ASSERT_EQ(config.tui_ms, 10);
	config = load_config_ok("(tui 60000)" DEV);
	ASSERT_EQ(config.tui_ms, 60000);
	config = load_config_ok("(endpoint \"ep\") (tui 500)" DEV);
	ASSERT_EQ(config.tui_ms, 500);
	static const struct cfg_case cases[] = {
		{ "(tui 9)" DEV, "tui" },
		{ "(tui 60001)" DEV, "tui" },
		{ "(tui fast)" DEV, "tui" },
		{ "(tui)" DEV, "tui" },
		{ "(tui 100) (tui 200)" DEV, "more than once" },
		/* It belongs to the context: the old endpoint key is rejected and points at the new form. */
		{ "(endpoint \"ep\" (show-registers 250))" DEV, "top level" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigUserDefinedFunctionCodes)
{
	ts_loaded_t			config = { 0 };
	const device_function_t*	fc;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"vendor-status\" (id (modbus #x41)) (on (modbus \"01 0a\") (reply \"00 12 34\")) (on (modbus \"02\") (registers holding 0 1)) (on (modbus \"\") (exception 4))) (function \"fc\" (id (modbus 100)) (on (modbus \"\") (echo))))");
	ASSERT_EQ(config.devices[0]->function_count, 2);
	fc = device_find_function(config.devices[0], 0x41);
	ASSERT_EQ(fc != NULL && strcmp(fc->name, "vendor-status") == 0 && fc->case_count == 3);
	ASSERT_EQ(fc->cases[0].modbus_prefix_len == 2 && fc->cases[0].modbus_prefix[0] == 0x01 && fc->cases[0].modbus_prefix[1] == 0x0A);
	ASSERT_EQ(fc->cases[0].action == FUNCTION_REPLY && fc->cases[0].reply_size == 3 && fc->cases[0].reply[2] == 0x34);
	ASSERT_EQ(fc->cases[1].action == FUNCTION_REGISTERS && fc->cases[1].space == SPACE_HOLDING &&
		  fc->cases[1].count == 1);
	ASSERT_EQ(fc->cases[2].modbus_prefix_len == 0 && fc->cases[2].action == FUNCTION_EXCEPTION &&
		  fc->cases[2].exception_code == 4);
	fc = device_find_function(config.devices[0], 100);
	ASSERT_EQ(fc != NULL && fc->case_count == 1 && fc->cases[0].modbus_prefix_len == 0 &&
		  fc->cases[0].action == FUNCTION_ECHO);
}

TEST(ConfigFunctionErrors)
{
	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus 3)) (on (modbus \"\") (echo))))",
		  "function code 3 (0x03) is implemented by elk and cannot be redefined" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus 128)) (on (modbus \"\") (echo))))", "between 1 and 127" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41))))", "needs at least one" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (reply \"1\"))))",
		  "is not a list of hex bytes" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"zz\") (echo))))",
		  "is not a list of hex bytes" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (registers holding 0 126))))", "COUNT 1-125" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (registers coil 65535 2))))", "below 65536" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (registers tables 0 1))))",
		  "coil, discrete, input or holding" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (exception 0))))", "exception" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (frob))))", "expected (reply" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (echo))) (function \"fd\" (id (modbus #x41)) (on (modbus \"\") (echo))))",
		  "with that Modbus function code is already defined" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (echo))) (function \"fc\" (id (modbus #x42)) (on (modbus \"\") (echo))))",
		  "with that name is already defined" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (on (modbus \"\") (echo))))", "needs an (id (modbus CODE))" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus (holding 0))) (on (modbus \"\") (echo))))", "between 1 and 127" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41) (mqtt \"/fc\")) (on (modbus \"\") (echo))))", "over Modbus only for now" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (echo)))", "unknown option 'echo'. Allowed: id, on" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (echo))))", "expected (on (modbus" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on \"01\" (echo))))", "expected a selector" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (mqtt \"/x\") (echo))))", "expected a selector" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"fc\" (id (modbus #x41)) (on (modbus \"01\") (modbus \"02\") (echo))))", "given twice" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function \"Bad Name\" (id (modbus #x41)) (on (modbus \"\") (echo))))", "lowercase letters" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (function-code #x41 \"fc\" (echo)))", "function-code was replaced by (function" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigBuiltinFunctionCodesMatchThePduHandler)
{
	for (u32 fc = 0; fc < 256; fc++)
		ASSERT_EQ(config_fc_is_builtin((u8)fc), modbus_fc_is_builtin((u8)fc));
}

TEST(ConfigParsesSineLagAndNoise)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev = NULL;
	u16		w = 0;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (type s16) (lag (target (holding 1)) (tau-ms 1000) (initial 200))) (point \"holding-1\" (id (modbus (holding 1))) (static 300)) (point \"input-1\" (id (modbus (input 1))) (sine (offset 10) (amplitude 5) (period-ms 4000) (phase-deg 0))) (point \"input-2\" (id (modbus (input 2))) (lag (target 50) (tau-ms 1000) (gain 2) (offset 1)) (noise (amplitude 1))) (point \"input-3\" (id (modbus (input 3))) (static 7) (noise (amplitude 2) (every-ms 50) (distribution gaussian))) (point \"input-4\" (id (modbus (input 4))) (ramp (from 0) (to 10)) (noise (amplitude 0.5) (distribution uniform))))");
	dev = config.devices[0];
	/* A point that follows another comes after it, so a description can define it (the file named it first). */
	ASSERT_EQ(dev->points[1].kind == POINT_MODEL && dev->points[1].model.shape == MODEL_LAG);
	ASSERT_EQ(dev->points[4].kind == POINT_MODEL && dev->points[4].model.noise.gaussian);
	ASSERT_EQ(dev->points[5].kind == POINT_RAMP && dev->points[5].model.noise.every_ms == 1000);
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 0, 1, &w));
	ASSERT_EQ(w, 200);
	device_tick(dev, dev->start_ms + 1000);
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 0, 1, &w));
	ASSERT_EQ(w, 263);
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 1, 1, &w));
	ASSERT_EQ(w, 15);

	/* a lag without (initial ...) starts at its goal, even if the target is declared later */
	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (lag (target (holding 1)) (tau-ms 1000))) (point \"holding-1\" (id (modbus (holding 1))) (static 300)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_INPUT, 0, 1, &w));
	ASSERT_EQ(w, 300);
}

TEST(ConfigMachinesCannotDriveModeledPoints)
{
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (sine (offset 0) (amplitude 1) (period-ms 100))) (machine m (initial idle)  (state idle (on-enter (set! (holding 0) 3)))))",
		     "machine cannot drive a ramp or modeled point");
}

TEST(ConfigParsesDegradation)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev = NULL;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (static 10) (degradation (drift-per-hour -0.5))) (point \"input-1\" (id (modbus (input 1))) (sine (offset 0) (amplitude 1) (period-ms 100)) (noise (amplitude 1)) (degradation (after-ms 60000) (noise-growth-per-hour 2) (stuck-after-ms 0) (fail-after-ms 4294967295))) (point \"holding-2\" (id (modbus (holding 2))) (ramp (from 0) (to 10)) (degradation (after-ms 5) (drift-per-hour 1))) (point \"coil-0\" (id (modbus (coil 0))) (static on) (degradation (stuck-after-ms 100) (fail-after-ms 0))) (point \"discrete-0\" (id (modbus (discrete 0))) (static off) (degradation (fail-after-ms 5))))");
	dev = config.devices[0];
	ASSERT_EQ(dev->points[0].kind == POINT_MODEL &&
		  dev->points[0].model.degradation.drift_per_hour == -0.5 &&
		  !dev->points[0].model.degradation.has_stuck &&
		  !dev->points[0].model.degradation.has_fail);
	ASSERT_EQ(dev->points[1].model.degradation.after_ms == 60000 &&
		  dev->points[1].model.degradation.noise_growth_per_hour == 2 &&
		  dev->points[1].model.degradation.has_stuck &&
		  dev->points[1].model.degradation.stuck_after_ms == 0 &&
		  dev->points[1].model.degradation.has_fail &&
		  dev->points[1].model.degradation.fail_after_ms == 4294967295u);
	ASSERT_EQ(dev->points[2].kind == POINT_RAMP &&
		  dev->points[2].model.degradation.drift_per_hour == 1);
	ASSERT_EQ(dev->points[3].kind == POINT_MODEL &&
		  dev->points[3].model.degradation.has_fail &&
		  dev->points[3].model.degradation.fail_after_ms == 0);
	/* fail-after-ms 0 fails from the first request */
	ASSERT_EQ(device_range_failed(dev, SPACE_COIL, 0, 1));
	ASSERT_EQ(!device_range_failed(dev, SPACE_INPUT, 0, 2));
	ASSERT_EQ(!device_range_failed(dev, SPACE_DISCRETE, 0, 1));
	device_tick(dev, dev->start_ms + 5);
	ASSERT_EQ(device_range_failed(dev, SPACE_DISCRETE, 0, 1));
}

TEST(ConfigParsesSixtyFourBitTypesWordOrderAndByteOrder)
{
	ts_loaded_t	config = { 0 };
	u16		w[4] = { 0 };

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u64) (static #x0102030405060708)) (point \"holding-4\" (id (modbus (holding 4))) (type u64) (word-order low-first) (static #x0102030405060708)) (point \"holding-8\" (id (modbus (holding 8))) (type s64) (byte-order little) (static -2)) (point \"holding-12\" (id (modbus (holding 12))) (type float64) (static 1.0)) (point \"holding-16\" (id (modbus (holding 16))) (type float32) (byte-order little) (static 1.5)) (point \"holding-18\" (id (modbus (holding 18))) (type u16) (byte-order little) (static #x1234)) (point \"holding-20\" (id (modbus (holding 20))) (type float64) (static +nan.0)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 4, w));
	ASSERT_EQ(w[0] == 0x0102 && w[1] == 0x0304 && w[2] == 0x0506 && w[3] == 0x0708);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 4, 4, w));
	ASSERT_EQ(w[0] == 0x0708 && w[1] == 0x0506 && w[2] == 0x0304 && w[3] == 0x0102);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 8, 4, w));
	ASSERT_EQ(w[0] == 0xFFFF && w[1] == 0xFFFF && w[2] == 0xFFFF && w[3] == 0xFEFF);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 12, 4, w));
	ASSERT_EQ(w[0] == 0x3FF0 && w[1] == 0 && w[2] == 0 && w[3] == 0);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 16, 2, w));
	ASSERT_EQ(w[0] == 0xC03F && w[1] == 0);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 18, 1, w));
	ASSERT_EQ(w[0], 0x3412);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 20, 1, w));
	ASSERT_EQ(w[0], 0x7FF8);
}

TEST(ConfigStaticSixtyFourBitIntegersAreExact)
{
	ts_loaded_t	config = { 0 };
	u16		w[4] = { 0 };

	/* s7 reads integers as 64-bit: 2^63-1 and (as hex) 2^64-1 do not go through a double. */
	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type s64) (static 9223372036854775807)) (point \"holding-4\" (id (modbus (holding 4))) (type u64) (static #xFFFFFFFFFFFFFFFF)) (point \"holding-8\" (id (modbus (holding 8))) (type s64) (static -9223372036854775808)) (point \"holding-12\" (id (modbus (holding 12))) (type u64) (static 9007199254740993)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 4, w));
	ASSERT_EQ(w[0] == 0x7FFF && w[1] == 0xFFFF && w[2] == 0xFFFF && w[3] == 0xFFFF);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 4, 4, w));
	ASSERT_EQ(w[0] == 0xFFFF && w[1] == 0xFFFF && w[2] == 0xFFFF && w[3] == 0xFFFF);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 8, 4, w));
	ASSERT_EQ(w[0] == 0x8000 && w[1] == 0 && w[2] == 0 && w[3] == 0);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 12, 4, w));
	ASSERT_EQ(w[0] == 0x0020 && w[1] == 0 && w[2] == 0 && w[3] == 0x0001);	/* 2^53 + 1 */
}

/* The loader hands values on in elk_point_t, whose members are typed: the registers must not change. */
TEST(ConfigStaticValuesOutsideTheTypeAreClamped)
{
	ts_loaded_t	config = { 0 };
	u16		w[8] = { 0 };

	config = load_ok("(device \"dev-1\" (id (modbus 1))"
			 " (point \"a\" (id (modbus (holding 0))) (static 70000) (access private))"
			 " (point \"b\" (id (modbus (holding 1))) (static -1) (access private))"
			 " (point \"c\" (id (modbus (holding 2))) (static 1.5) (access private))"
			 " (point \"d\" (id (modbus (holding 3))) (type s16) (static -70000) (access private))"
			 " (point \"e\" (id (modbus (holding 4))) (type float32) (static 1e39) (access private))"
			 " (point \"f\" (id (modbus (holding 6))) (type u32) (static 5000000000) (access private)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 8, w));
	ASSERT_EQ(w[0], 65535);
	ASSERT_EQ(w[1], 0);
	ASSERT_EQ(w[2], 2);
	ASSERT_EQ(w[3], 0x8000);
	ASSERT_EQ(w[4], 0x7F80);	/* +infinity */
	ASSERT_EQ(w[5], 0);
	ASSERT_EQ(w[6], 0xFFFF);
	ASSERT_EQ(w[7], 0xFFFF);
}

TEST(ConfigParsesStringPoints)
{
	ts_loaded_t	config = { 0 };
	u16		w[4] = { 0 };
	char		text[16];

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 3) (static \"ABCDE\")) (point \"holding-10\" (id (modbus (holding 10))) (type string) (length 2) (padding space) (static \"HI\")) (point \"input-20\" (id (modbus (input 20))) (type string) (length 2) (byte-order little) (static \"ABCD\")) (point \"holding-30\" (id (modbus (holding 30))) (type string) (length 1) (count 3) (static \"X\")) (point \"holding-40\" (id (modbus (holding 40))) (type string) (length 2)))");
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 0, 3, w));
	ASSERT_EQ(w[0] == 0x4142 && w[1] == 0x4344 && w[2] == 0x4500);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 10, 2, w));
	ASSERT_EQ(w[0] == 0x4849 && w[1] == 0x2020);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_INPUT, 20, 2, w));
	ASSERT_EQ(w[0] == 0x4241 && w[1] == 0x4443);
	ASSERT_SUCCESS(device_get_string(config.devices[0], SPACE_HOLDING, 32, text, sizeof(text)));
	ASSERT_EQ(text, "X");
	ASSERT_SUCCESS(device_get_string(config.devices[0], SPACE_HOLDING, 40, text, sizeof(text)));
	ASSERT_EQ(text[0], '\0');
}

TEST(ConfigRejectsBadPointOptions)
{
	static const struct cfg_case cases[] = {
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (static \"AB\")))", "(length" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 0)))", "between 1 and 123" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 124)))", "between 1 and 123" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 1) (static \"ABC\")))",
		  "longer than 2 bytes" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (static \"caf\xc3\xa9\")))",
		  "printable ASCII" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (static \"a\\tb\")))", "printable ASCII" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (static 5)))", "text in double quotes" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (ramp (from 0) (to 1))))",
		  "can only be (static" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (sine (offset 0) (amplitude 1) (period-ms 100))))",
		  "can only be (static" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (static \"A\") (noise (amplitude 1))))",
		  "cannot have (noise" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (word-order low-first)))",
		  "no word order" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2) (padding tab)))", "padding" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u16) (padding space)))", "only apply to (type string)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u16) (length 2)))", "only apply to (type string)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (type string) (length 2)))", "remove (type" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2)) (point \"holding-1\" (id (modbus (holding 1))) (static 1)))",
		  "already used" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (byte-order middle)))", "byte-order" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (byte-order little)))", "remove (byte-order" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u64) (static 1.5) (static 2)))", "static" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-65533\" (id (modbus (holding 65533))) (type u64)))", "does not fit" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u16) (static +nan.0)))", "only float32 and float64" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2)) (point \"holding-5\" (id (modbus (holding 5)))) (machine m (initial idle)  (state idle (on-enter (set! (holding 0) 1)))))",
		  "machine cannot drive a string point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2)) (point \"holding-5\" (id (modbus (holding 5)))) (machine m (initial idle)  (state idle (on-enter (when (< (holding 0) 1) (set! (holding 5) 2))))))",
		  "a string point has no number to read" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2)) (machine m (initial idle) (state-register (holding 0)) (state idle)))",
		  "state register cannot name a string point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type string) (length 2)) (point \"holding-5\" (id (modbus (holding 5)))) (machine m (initial idle) (state idle)  (on-write (holding 0) (set! (holding 5) 1))))",
		  "on-write cannot watch a string point" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (permission read-only)))",
		  "unknown option 'permission'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (rocker 0))) (access write-only)))", "unknown space 'rocker'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (modbus (holding 70000))) (access private)))", "address must be between 0 and 65535" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (nope 1))))", "unknown option 'nope'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"p\" (id (mqtt \"/bad/+/topic\"))))", "without '+' or '#'" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) (access read-only)))",
		  "only coil, holding and points without a Modbus id can refuse client writes" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (access private) (access private)))",
		  "option 'access' is given more than once" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"discrete-0\" (id (modbus (discrete 0))) (access read-only)))",
		  "only coil, holding and points without a Modbus id can refuse client writes" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock fortnight)))", "unknown clock field" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock)))", "expected (clock FIELD)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock unix)))", "clock unix needs a 32-bit or 64-bit type" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type float32) (clock year)))",
		  "clock points need an integer register type" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) (clock year)))",
		  "coils and discrete inputs can only be (static on/off)" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock year) (static 1)))", "only one of" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock year) (noise (amplitude 1))))", "cannot have (noise" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock year (tz 1))))", "tz" },
		{ "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock year)) (machine m (initial idle) (state idle (on-enter (set! (holding 0) 3)))))",
		  "machine cannot drive" },
	};
	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigSixtyFourBitPointsWorkInMachines)
{
	ts_loaded_t	config = { 0 };
	u16		w[4] = { 0 };

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u64) (static 5)) (point \"holding-4\" (id (modbus (holding 4))) (type float64)) (machine m (initial idle)\n  (state idle (on-enter (set! (holding 4) (+ (holding 0) 0.5))))))");
	device_tick(config.devices[0], 1);
	ASSERT_SUCCESS(device_read(config.devices[0], SPACE_HOLDING, 4, 4, w));
	ASSERT_EQ(w[0] == 0x4016 && w[1] == 0 && w[2] == 0 && w[3] == 0);	/* 5.5 */
}

TEST(ConfigParsesPointAccess)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev    = NULL;
	u16		nine   = 9;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (type u32) (static 7) (access read-only)) (point \"holding-2\" (id (modbus (holding 2))) (static 1)) (point \"holding-3\" (id (modbus (holding 3))) (static 1) (count 2) (access read-only)) (point \"coil-0\" (id (modbus (coil 0))) (static on) (count 2) (access read-only)) (point \"coil-2\" (id (modbus (coil 2)))))");
	dev = config.devices[0];
	ASSERT_EQ(dev->points[0].read_only && !dev->points[1].read_only);
	ASSERT_EQ(dev->points[2].read_only && dev->points[3].read_only);
	ASSERT_EQ(dev->points[4].read_only && dev->points[5].read_only && !dev->points[6].read_only);
	ASSERT_FAILURE(device_client_write(dev, SPACE_HOLDING, 3, 1, &nine));
	ASSERT_SUCCESS(device_client_write(dev, SPACE_HOLDING, 2, 1, &nine));
}

TEST(ConfigClockPointsShowTheWallClock)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev    = NULL;
	u16		out[4];
	u16		nine   = 9;

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock year (utc on))) (point \"holding-1\" (id (modbus (holding 1))) (clock month (utc on))) (point \"holding-2\" (id (modbus (holding 2))) (clock day (utc on))) (point \"holding-3\" (id (modbus (holding 3))) (clock weekday (utc on))) (point \"holding-4\" (id (modbus (holding 4))) (clock hour (utc on))) (point \"holding-5\" (id (modbus (holding 5))) (clock minute (utc on))) (point \"holding-6\" (id (modbus (holding 6))) (clock second (utc on))) (point \"input-10\" (id (modbus (input 10))) (type u32) (clock unix)) (point \"input-12\" (id (modbus (input 12))) (type s64) (clock unix (utc off))))");
	dev = config.devices[0];
	ASSERT_EQ(dev->points[0].kind == POINT_CLOCK && dev->points[0].clock_utc);
	dev->wall_fixed_ms = 1735685156789LL; /* Tue 2024-12-31 22:45:56 UTC */
	device_tick(dev, dev->start_ms + 1);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 0, 4, out));
	ASSERT_EQ(out[0] == 2024 && out[1] == 12 && out[2] == 31 && out[3] == 2);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 4, 3, out));
	ASSERT_EQ(out[0] == 22 && out[1] == 45 && out[2] == 56);
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 10, 2, out));
	ASSERT_EQ(out[0] == (u16)(1735685156u >> 16) && out[1] == (u16)(1735685156u & 0xFFFF));
	ASSERT_SUCCESS(device_read(dev, SPACE_INPUT, 12, 4, out));
	ASSERT_EQ(out[0] == 0 && out[1] == 0 && out[2] == (u16)(1735685156u >> 16));

	dev->wall_fixed_ms += 2 * 3600 * 1000 + 3000;
	device_tick(dev, dev->start_ms + 2);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 0, 1, out));
	ASSERT_EQ(out[0], 2025);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 6, 1, out));
	ASSERT_EQ(out[0], 59); /* 2025-01-01 00:45:59 */

	/* A client write freezes the point; a restart makes it live again. */
	ASSERT_SUCCESS(device_client_write(dev, SPACE_HOLDING, 6, 1, &nine));
	dev->wall_fixed_ms += 1000;
	device_tick(dev, dev->start_ms + 3);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 6, 1, out));
	ASSERT_EQ(out[0], 9);
	device_restart(dev, dev->start_ms + 4);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 6, 1, out));
	ASSERT_EQ(out[0], 0);
}

#ifndef _WIN32
TEST(ConfigClockLocalTimeFollowsTheTimeZone)
{
	ts_loaded_t	config = { 0 };
	device_t*	dev    = NULL;
	u16		out[2];

	config = load_ok("(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (clock hour)) (point \"holding-1\" (id (modbus (holding 1))) (clock day)))");
	dev = config.devices[0];
	dev->wall_fixed_ms = 1735685156789LL; /* 2024-12-31 22:45:56 UTC */
	setenv("TZ", "UTC-3", 1);
	tzset();
	device_tick(dev, dev->start_ms + 1);
	ASSERT_SUCCESS(device_read(dev, SPACE_HOLDING, 0, 2, out));
	ASSERT_EQ(out[0] == 1 && out[1] == 1);
	unsetenv("TZ");
	tzset();
}
#endif


/* One config text of the multi-endpoint table and the error fragment it must fail with (NULL: it must load). */
struct multi_case {
	const char*	name;
	const char*	text;
	const char*	error;
};

#define S(id, extra)	"(endpoint \"" id "\" " extra ")"
#define D(unit, endpoints) "(device \"dev-" STR(__COUNTER__) "\" (id (modbus " STR(unit) ")) " endpoints " (point \"holding-0\" (id (modbus (holding 0)))))"

TEST(ConfigSeveralServersTable)
{
	static const struct multi_case cases[] = {
		{ "two endpoints, devices assigned",
		  S("a", "(port 1601)") S("b", "(link udp) (port 1601)") D(1, "(endpoints \"a\" \"b\")") D(2, "(endpoints \"b\")"),
		  NULL },
		{ "same unit id on endpoints that share no device",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints \"a\")") D(1, "(endpoints \"b\")"),
		  NULL },
		{ "same unit id on a shared endpoint",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints \"a\" \"b\")") D(1, "(endpoints \"b\")"),
		  "both use unit-id 1" },
		{ "any-unit once per endpoint",
		  S("a", "(port 1601)") S("b", "(port 1602)")
		  "(device \"dev-1\" (id (modbus 1)) (any-unit on) (endpoints \"a\") (point \"holding-0\" (id (modbus (holding 0)))))(device \"dev-2\" (id (modbus 2)) (any-unit on) (endpoints \"b\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  NULL },
		{ "any-unit twice on one endpoint",
		  S("a", "(port 1601)") S("b", "(port 1602)")
		  "(device \"dev-1\" (id (modbus 1)) (any-unit on) (endpoints \"a\") (point \"holding-0\" (id (modbus (holding 0)))))(device \"dev-2\" (id (modbus 2)) (any-unit on) (endpoints \"a\" \"b\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "both set any-unit" },
		{ "unit 0 is fine on tcp, not on the rtu endpoint of the same file",
		  S("a", "(port 1601)") S("b", "(modbus rtu) (port 1602)") D(0, "(endpoints \"a\")") D(3, "(endpoints \"b\")"),
		  NULL },
		{ "unit 0 on an rtu endpoint",
		  S("a", "(port 1601)") S("b", "(modbus rtu) (port 1602)") D(0, "(endpoints \"a\" \"b\")"),
		  "not valid for RTU/ASCII" },
		{ "checksum corruption is checked per endpoint",
		  S("a", "(modbus rtu) (port 1601)") S("b", "(port 1602)")
		  "(device \"dev-1\" (id (modbus 1)) (endpoints \"a\") (fault (kind corrupt) (percent 10) (mode checksum)) (point \"holding-0\" (id (modbus (holding 0)))))"
		  D(2, "(endpoints \"b\")"),
		  NULL },
		{ "checksum corruption on an endpoint without checksum",
		  S("a", "(modbus rtu) (port 1601)") S("b", "(port 1602)")
		  "(device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\") (fault (kind corrupt) (percent 10) (mode checksum)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "not valid for transport tcp" },
		{ "several endpoints need ids",
		  S("a", "(port 1601)") "(endpoint (port 1602))" D(1, "(endpoints \"a\")"),
		  "expected (endpoint \"NAME\" ...)" },
		{ "duplicate ids",
		  S("a", "(port 1601)") S("a", "(port 1602)") D(1, "(endpoints \"a\")"),
		  "both use id 'a'" },
		{ "bad id characters",
		  S("a b", "(port 1601)") D(1, ""),
		  "must be 1 to 31 lowercase letters, digits or '-'" },
		{ "a device must name its endpoint",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints \"a\")") D(2, ""),
		  "is not assigned to an endpoint" },
		{ "unknown endpoint",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints \"a\" \"c\")"),
		  "names 'c'" },
		{ "an endpoint without devices",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints \"a\")"),
		  "endpoint 'b' serves no device" },
		{ "endpoints given twice",
		  S("a", "(port 1601)") S("b", "(port 1602)") "(device \"dev-1\" (id (modbus 1)) (endpoints \"a\") (endpoints \"b\") (point \"holding-0\" (id (modbus (holding 0)))))",
		  "endpoints is given more than once" },
		{ "endpoint listed twice",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints \"a\" \"a\")"),
		  "listed twice" },
		{ "empty endpoints list",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints)"),
		  "at least one endpoint name" },
		{ "endpoints are strings",
		  S("a", "(port 1601)") S("b", "(port 1602)") D(1, "(endpoints a)"),
		  "endpoint names are strings" },
		{ "endpoints without any (endpoint (id ...))",
		  S("b", "(port 1601)") D(1, "(endpoints \"a\")"),
		  "names 'a'" },
		{ "one named endpoint serves every device",
		  S("a", "(port 1601)") D(1, "") D(2, ""),
		  NULL },
		{ "same tcp port",
		  S("a", "(port 1601)") S("b", "(modbus rtu) (port 1601)") D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  "both listen on TCP port 1601" },
		{ "same port, tcp and udp",
		  S("a", "(port 1601)") S("b", "(link udp) (port 1601)") D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  NULL },
		{ "same port, different loopback addresses",
		  S("a", "(port 1601) (address \"127.0.0.1\")") S("b", "(port 1601) (address \"127.0.0.2\")")
		  D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  NULL },
		{ "same port, wildcard and an address",
		  S("a", "(port 1601) (address \"0.0.0.0\")") S("b", "(port 1601) (address \"127.0.0.2\")")
		  D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  "both listen on TCP port 1601" },
		{ "same udp port",
		  S("a", "(link udp) (port 1601)") S("b", "(link udp) (modbus ascii) (port 1601)")
		  D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  "both listen on UDP port 1601" },
		{ "http endpoint against a tcp port",
		  S("a", "(port 1601) (http (port 1700))") S("b", "(port 1700)") D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  "both listen on TCP port 1700" },
		{ "http endpoint against a udp port",
		  S("a", "(port 1601) (http (port 1700))") S("b", "(link udp) (port 1700)") D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  NULL },
		{ "two http endpoints",
		  S("a", "(port 1601) (http (port 1700))") S("b", "(port 1602) (http (port 1700))")
		  D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  "both listen on TCP port 1700" },
		{ "same serial device",
		  S("a", "(link serial) (modbus rtu) (path \"/dev/ttyS9\")") S("b", "(link serial) (modbus ascii) (path \"/dev/ttyS9\")")
		  D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  "both use the serial device /dev/ttyS9" },
		{ "two ptys",
		  S("a", "(link pty) (modbus rtu)") S("b", "(link pty) (modbus ascii)") D(1, "(endpoints \"a\")") D(2, "(endpoints \"b\")"),
		  NULL },
	};

	for (u32 i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		config_t	c = { 0 };
		char		e[512] = "";
		bool		ok;

		test_case = cases[i].name;
		ok = ts_load_config_text(cases[i].text, &c, e, sizeof(e));
		if (cases[i].error)
		{
			ASSERT_EQ(!ok);
			ASSERT_MSG(strstr(e, cases[i].error) != NULL, "case: %s, got: %s", test_case, e);
		}
		else
		{
			ASSERT_MSG(ok, "case: %s, got: %s", test_case, e);
		}
	}
	test_case = 0;
}

TEST(ConfigServersListsAndDefaults)
{
	config_t	c;

	/* No (endpoint ...): no endpoint at all; the devices exist and stay unassigned. */
	c = load_config_ok(DEV);
	ts_loaded_t	loaded = load_ok(DEV);
	ASSERT_EQ(c.endpoint_count == 0);
	ASSERT_EQ(loaded.devices[0]->endpoint_count, 0);

	/* One named server is assigned to every device that lists none. */
	c = load_config_ok("(endpoint \"main\" (port 1601))" DEV " (device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0)))))");
	loaded = load_ok("(endpoint \"main\" (port 1601))" DEV " (device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(c.endpoint_count == 1 && strcmp(c.endpoints[0].options.name, "main") == 0);
	ASSERT_EQ(loaded.devices[0]->endpoint_count == 1 && device_bound_to(loaded.devices[0], "main") &&
		  device_bound_to(loaded.devices[1], "main") && !device_bound_to(loaded.devices[0], "other"));

	/* Several servers keep their own settings, in file order. */
	c = load_config_ok(S("x", "(link udp) (port 1701) (seed 3)") S("y", "(port 1702) (idle-timeout-ms 500)")
		    D(1, "(endpoints \"x\" \"y\")"));
	loaded = load_ok(S("x", "(link udp) (port 1701) (seed 3)") S("y", "(port 1702) (idle-timeout-ms 500)")
		    D(1, "(endpoints \"x\" \"y\")"));
	ASSERT_EQ(c.endpoint_count == 2 && transport_of(c.endpoints[0].options.link.kind, c.endpoints[0].options.framing) == XPORT_UDP && c.endpoints[0].options.link.tcp.port == 1701 &&
		  transport_of(c.endpoints[1].options.link.kind, c.endpoints[1].options.framing) == XPORT_TCP && c.endpoints[1].options.link.tcp.idle_timeout_ms == 500);
	ASSERT_EQ(device_bound_to(loaded.devices[0], "x") && device_bound_to(loaded.devices[0], "y") && !device_bound_to(loaded.devices[0], "z"));

	/* A device is seeded by the first server (in file order) that serves it. */
	c = load_config_ok(S("x", "(port 1701) (seed 5)") S("y", "(port 1702) (seed 9)")
		    "(device \"dev-1\" (id (modbus 1)) (endpoints \"y\" \"x\") (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)))(device \"dev-2\" (id (modbus 2)) (endpoints \"y\") (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)))");
	loaded = load_ok(S("x", "(port 1701) (seed 5)") S("y", "(port 1702) (seed 9)")
		    "(device \"dev-1\" (id (modbus 1)) (endpoints \"y\" \"x\") (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)))(device \"dev-2\" (id (modbus 2)) (endpoints \"y\") (point \"holding-0\" (id (modbus (holding 0)))) (machine m (initial idle) (state idle)))");
	ASSERT_EQ(loaded.devices[0]->machines->seed == 5 && loaded.devices[1]->machines->seed == 9);
}

TEST(ConfigAtMostEightServers)
{
	char		text[4096] = "";
	char		e[256]     = "";
	config_t	c          = { 0 };
	size_t		n          = 0;

	for (int i = 0; i < 9; i++)
	{
		n += (size_t)snprintf(text + n, sizeof(text) - n, "(endpoint \"s%d\" (port %d)) ", i, 1800 + i);
		if (i == 7)
		{
			(void)snprintf(text + n, sizeof(text) - n,
				       "(device \"dev-1\" (id (modbus 1)) (endpoints \"s0\" \"s1\" \"s2\" \"s3\" \"s4\" \"s5\" \"s6\" \"s7\") (point \"holding-0\" (id (modbus (holding 0)))))");
			ASSERT_EQ(ts_load_config_text(text, &c, e, sizeof(e)));
			ASSERT_EQ(c.endpoint_count, 8);
		}
	}
	snprintf(text + n, sizeof(text) - n, "(device \"dev-1\" (id (modbus 1)) (endpoints \"s0\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ASSERT_EQ(!ts_load_config_text(text, &c, e, sizeof(e)) && strstr(e, "too many (endpoint") != NULL);
}

#define CUSTOM_DEV "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 10)) (point \"holding-1\" (id (modbus (holding 1))) (static 20)) (point \"coil-0\" (id (modbus (coil 0))) (static #f))"
#define CUSTOM_SET "(do (set! (holding 0) 1))"

/* Sends one request through the whole request path (custom faults included). */
static u32
custom_request(device_t* dev, rng_t* rng, const u8* req, u32 len, u8* resp, fault_decision_t* decision)
{
	return modbus_handle_request(dev, rng, 0, req, len, resp, decision);
}

TEST(ConfigCustomFaultParsesEveryForm)
{
	ts_loaded_t	config = load_ok(CUSTOM_DEV
		" (fault (kind custom) (name \"a\") (every 3) (fire 2) " CUSTOM_SET ")"
		" (fault (kind custom) (name \"b\") (percent 25) (function-codes 3 4) (address 0 9)"
		"  (do (set! (holding 0) 2)) (else (set! (holding 0) 3)))"
		" (fault (kind custom) (name \"c\") (target (holding 1))"
		"  (schedule (step (after-ms 100) (count 2))) (do (set! self 1)))"
		" (fault (kind drop) (percent 10)))");
	const device_t*	dev = config.devices[0];

	ASSERT_EQ(dev->custom_faults.count, 3);
	ASSERT_EQ(strcmp(dev->custom_faults.faults[0].name, "a"), 0);
	ASSERT_EQ(dev->custom_faults.faults[0].every, 3);
	ASSERT_EQ(dev->custom_faults.faults[0].fire, 2);
	ASSERT_EQ(dev->custom_faults.faults[0].target.kind, FAULT_TARGET_DEVICE);
	ASSERT_EQ(dev->custom_faults.faults[1].percent, 25);
	ASSERT_EQ(dev->custom_faults.faults[1].fc_count, 2);
	ASSERT_EQ(dev->custom_faults.faults[1].fcs[1], 4);
	ASSERT_EQ(dev->custom_faults.faults[1].address_filter);
	ASSERT_EQ(dev->custom_faults.faults[1].address_last, 9);
	ASSERT_EQ(dev->custom_faults.faults[2].target.kind, FAULT_TARGET_POINT);
	ASSERT_EQ(dev->custom_faults.faults[2].target.space, SPACE_HOLDING);
	ASSERT_EQ(dev->custom_faults.faults[2].target.address, 1);
	ASSERT_EQ(dev->custom_faults.faults[2].schedule_count, 1);
	ASSERT_EQ(dev->faults.present, FAULT_BIT(FAULT_DROP));
}

TEST(ConfigCustomFaultErrors)
{
	static const struct cfg_case cases[] = {
		{ CUSTOM_DEV " (fault (kind custom) " CUSTOM_SET "))", "missing required option (name" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\")))", "missing required option (do" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (do)))", "do needs at least one statement" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") " CUSTOM_SET " (else)))",
		  "else needs at least one statement" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a b\") " CUSTOM_SET "))", "may only contain" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"\") " CUSTOM_SET "))", "must not be empty" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"0123456789012345678901234567890123\") "
		  CUSTOM_SET "))", "at most 31 characters" },
		{ CUSTOM_DEV " (fault (kind custom) (name 3) " CUSTOM_SET "))", "expected text" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") " CUSTOM_SET ")"
		  " (fault (kind custom) (name \"a\") " CUSTOM_SET "))",
		  "device already has a custom fault named 'a'" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") " CUSTOM_SET ")"
		  " (fault (kind custom) (name \"b\") " CUSTOM_SET ")"
		  " (fault (kind custom) (name \"c\") " CUSTOM_SET ")"
		  " (fault (kind custom) (name \"d\") " CUSTOM_SET ")"
		  " (fault (kind custom) (name \"e\") " CUSTOM_SET "))", "at most 4 custom faults" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (delay-ms 5) " CUSTOM_SET "))",
		  "not valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (code 5) " CUSTOM_SET "))",
		  "not valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (effect drop) " CUSTOM_SET "))",
		  "unknown option 'effect'" },
		{ CUSTOM_DEV " (fault (kind drop) (name \"a\")))", "name is only valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind drop) (every 3)))", "every is only valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind drop) (target (holding 0))))", "target is only valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind drop) " CUSTOM_SET "))", "do is only valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind delay) (delay-ms 5) (function-codes 3)))",
		  "function-codes is only valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind drop) (address 0 1)))", "address is only valid for kind custom" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (percent 5) (every 3) " CUSTOM_SET "))",
		  "percent cannot be combined with every" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (percent 5)"
		  " (schedule (step (after-ms 1) (count 1))) " CUSTOM_SET "))",
		  "percent cannot be combined with schedule" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (every 3)"
		  " (schedule (step (after-ms 1) (count 1))) " CUSTOM_SET "))",
		  "every cannot be combined with schedule" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (fire 1) " CUSTOM_SET "))",
		  "fire needs (every N)" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (every 1) " CUSTOM_SET "))",
		  "between 2 and 65535" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (every 3) (fire 3) " CUSTOM_SET "))",
		  "fire" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (percent 101) " CUSTOM_SET "))",
		  "between 0 and 100" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (function-codes) " CUSTOM_SET "))",
		  "at least one function code" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (function-codes 0) " CUSTOM_SET "))",
		  "between 1 and 127" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (function-codes 1 2 3 4 5 6 7 8 9) "
		  CUSTOM_SET "))", "at most 8 values" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (address 5) " CUSTOM_SET "))",
		  "expected (address FIRST LAST)" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (address 9 2) " CUSTOM_SET "))",
		  "must not be reversed" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (address 0 70000) " CUSTOM_SET "))",
		  "between 0 and 65535" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (target (holding 0)) (address 0 5)"
		  " (do (set! self 1))))", "address is only valid with a device target" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (target (holding 9)) (do (set! self 1))))",
		  "must name the first address of a configured point" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (target (bogus 0)) " CUSTOM_SET "))",
		  "expected (target (holding ADDRESS))" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (target holding) " CUSTOM_SET "))",
		  "expected (target (holding ADDRESS))" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (target (holding 70000)) " CUSTOM_SET "))",
		  "address must be between 0 and 65535" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (do (set! self 1))))",
		  "self needs a custom fault with a (target ...) point" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (do (set! (holding 0) (+ self 1)))))",
		  "self needs a custom fault with a (target ...) point" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (do (set! (holding 9) 1))))",
		  "set! target must name the first address of a configured point" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (do (set! (holding 0) (holding 9)))))",
		  "point read must name the first address of a configured point" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (do (var v 0))))", "custom fault 'a' do" },
		{ CUSTOM_DEV " (fault (kind custom) (name \"a\") (frob 1) " CUSTOM_SET "))",
		  "unknown option 'frob'" },
		{ CUSTOM_DEV " (machine m (initial idle) (state idle (on-tick (set! (holding 0) 5))))"
		  " (fault (kind custom) (name \"a\") " CUSTOM_SET "))", "is driven by a machine" },
		{ CUSTOM_DEV " (machine m (initial idle) (state idle (on-tick (set! (holding 0) 5))))"
		  " (fault (kind custom) (name \"a\") (do (set! (coil 0) #t)) (else (set! (holding 0) 1))))",
		  "custom fault 'a' else: set! target holding 0 is driven by a machine" },
		{ CUSTOM_DEV " (machine m (initial idle) (state idle (fault (kind custom) (name \"a\") "
		  CUSTOM_SET "))))", "custom faults are only valid in a device" },
	};

	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigCustomFaultDoRunsWhenFired)
{
	ts_loaded_t	config = load_ok(CUSTOM_DEV
		" (fault (kind custom) (name \"set\") (function-codes 3) (do (set! (holding 0) 77))))");
	device_t*	dev = config.devices[0];
	rng_t		rng;
	u8		req[5] = { 3, 0, 0, 0, 2 };
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	rng_seed(&rng, 1);
	ASSERT_EQ(custom_request(dev, &rng, req, sizeof(req), resp, &decision), 6);
	ASSERT_EQ(decision.custom_fired, 1);
	ASSERT_EQ(resp[3], 77);
	ASSERT_EQ(resp[5], 20);
}

TEST(ConfigCustomFaultDoSeesRampsAtTheRequestTime)
{
	ts_loaded_t	config = load_ok(CUSTOM_DEV
		" (point \"input-5\" (id (modbus (input 5))) (ramp (from 0) (to 100) (step 1) (every-ms 1000)))"
		" (fault (kind custom) (name \"copy\") (function-codes 3) (do (set! (holding 0) (input 5)))))");
	device_t*	dev = config.devices[0];
	rng_t		rng;
	u8		req[5] = { 3, 0, 0, 0, 1 };
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	rng_seed(&rng, 1);
	ASSERT_EQ(modbus_handle_request(dev, &rng, dev->start_ms + 7000, req, sizeof(req), resp, &decision), 4);
	ASSERT_EQ(decision.custom_fired, 1);
	ASSERT_EQ(resp[3], 7);
}

TEST(ConfigCustomFaultElseRunsWhenNotFired)
{
	ts_loaded_t	config = load_ok(CUSTOM_DEV
		" (fault (kind custom) (name \"flip\") (every 2) (function-codes 1)"
		"  (do (set! (holding 0) 1)) (else (set! (holding 0) 2))))");
	device_t*	dev = config.devices[0];
	rng_t		rng;
	u8		coil_req[5] = { 1, 0, 0, 0, 1 };
	u8		read_req[5] = { 3, 0, 0, 0, 1 };
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	rng_seed(&rng, 1);
	(void)custom_request(dev, &rng, coil_req, sizeof(coil_req), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 1);
	(void)custom_request(dev, &rng, read_req, sizeof(read_req), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 0);
	ASSERT_EQ(resp[3], 1);	/* FC 3 does not match; the do body of the first FC 1 request ran */
	(void)custom_request(dev, &rng, coil_req, sizeof(coil_req), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 0);
	(void)custom_request(dev, &rng, read_req, sizeof(read_req), resp, &decision);
	ASSERT_EQ(resp[3], 2);	/* the second FC 1 request did not fire: else ran */
}

TEST(ConfigCustomFaultSelfNamesThePointTarget)
{
	ts_loaded_t	config = load_ok(CUSTOM_DEV
		" (fault (kind custom) (name \"self\") (target (holding 1)) (do (set! self (+ self 5)))))");
	device_t*	dev = config.devices[0];
	rng_t		rng;
	u8		on_target[5] = { 3, 0, 1, 0, 1 };
	u8		elsewhere[5] = { 3, 0, 0, 0, 1 };
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	rng_seed(&rng, 1);
	(void)custom_request(dev, &rng, elsewhere, sizeof(elsewhere), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 0);
	ASSERT_EQ(resp[3], 10);
	(void)custom_request(dev, &rng, on_target, sizeof(on_target), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 1);
	ASSERT_EQ(resp[3], 25);
}

TEST(ConfigCustomFaultDecouplesTwoCoupledPoints)
{
	/* holding 1 follows holding 0 unless coil 0 is on; the fault turns coil 0 on while it fires. */
	ts_loaded_t	config = load_ok(
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 10)) (point \"coil-0\" (id (modbus (coil 0))) (static #f)) (point \"holding-1\" (id (modbus (holding 1))) (static 10) (on-read (unless (coil 0) (set! self (holding 0))))) (fault (kind custom) (name \"decouple\") (target (holding 1)) (every 2)  (do (set! (coil 0) #t)) (else (set! (coil 0) #f))))");
	device_t*	dev = config.devices[0];
	rng_t		rng;
	u8		read_b[5] = { 3, 0, 1, 0, 1 };
	u8		write_a[5] = { 6, 0, 0, 0, 20 };
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	rng_seed(&rng, 1);
	(void)custom_request(dev, &rng, write_a, sizeof(write_a), resp, &decision);
	(void)custom_request(dev, &rng, read_b, sizeof(read_b), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 1);
	ASSERT_EQ(resp[3], 10);	/* decoupled: still the old value */
	(void)custom_request(dev, &rng, read_b, sizeof(read_b), resp, &decision);
	ASSERT_EQ(decision.custom_fired, 0);
	ASSERT_EQ(resp[3], 20);	/* coupled again */
}

TEST(ConfigCustomFaultFailedStatementStillServes)
{
	ts_loaded_t	config = load_ok(CUSTOM_DEV
		" (fault (kind custom) (name \"bad\") (function-codes 3)"
		"  (do (set! (holding 1) 99) (set! (holding 0) (/ 1 (- (holding 1) 99))))))");
	device_t*	dev = config.devices[0];
	rng_t		rng;
	u8		req[5] = { 3, 0, 0, 0, 2 };
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	rng_seed(&rng, 1);
	ASSERT_EQ(custom_request(dev, &rng, req, sizeof(req), resp, &decision), 6);
	ASSERT_EQ(decision.custom_fired, 1);
	ASSERT_EQ(resp[0], 3);	/* a normal answer, not exception 04 */
	ASSERT_EQ(resp[3], 10);
	ASSERT_EQ(resp[5], 99);	/* the statement before the failure ran */
}

TEST(ConfigServerFaultsAreParsedPerKind)
{
	config_t c = load_config_ok("(endpoint \"a\" (fault (kind delay) (delay-ms 250) (percent 40)) (fault (kind drop)) (fault (kind disconnect) (schedule (step (after-ms 10) (count 2)) (step (after-ms 0) (count 1)))) (fault (kind corrupt) (mode pdu) (percent 0))) (endpoint \"b\" (port 1503)) (device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ts_loaded_t	loaded = load_ok("(endpoint \"a\" (fault (kind delay) (delay-ms 250) (percent 40)) (fault (kind drop)) (fault (kind disconnect) (schedule (step (after-ms 10) (count 2)) (step (after-ms 0) (count 1)))) (fault (kind corrupt) (mode pdu) (percent 0))) (endpoint \"b\" (port 1503)) (device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\") (point \"holding-0\" (id (modbus (holding 0)))))");
	const fault_set_t* set = &c.endpoints[0].faults;

	ASSERT_EQ(set->present, FAULT_BIT(FAULT_DELAY) | FAULT_BIT(FAULT_DROP) | FAULT_BIT(FAULT_DISCONNECT) |
				FAULT_BIT(FAULT_CORRUPT));
	ASSERT_EQ(set->by_kind[FAULT_DELAY].delay_ms, 250);
	ASSERT_EQ(set->by_kind[FAULT_DELAY].percent, 40);
	ASSERT_EQ(set->by_kind[FAULT_DROP].percent, 100);
	ASSERT_EQ(set->by_kind[FAULT_DISCONNECT].schedule_count, 2);
	ASSERT_EQ(set->by_kind[FAULT_DISCONNECT].schedule[0].after_ms, 10);
	ASSERT_EQ(set->by_kind[FAULT_DISCONNECT].schedule[0].count, 2);
	ASSERT_EQ(set->by_kind[FAULT_CORRUPT].percent, 0);
	ASSERT_EQ(c.endpoints[1].faults.present, 0);
	ASSERT_EQ(loaded.devices[0]->faults.present, 0);
}

TEST(ConfigEndpointRestartFaultKeepsItsDownTime)
{
	config_t c = load_config_ok("(endpoint \"a\" (link udp) (port 1502) (fault (kind restart) (delay-ms 250) (schedule (step (after-ms 10) (count 1))))) (endpoint \"b\" (port 1503) (fault (kind restart))) (device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\") (point \"holding-0\" (id (modbus (holding 0)))))");
	ts_loaded_t	loaded = load_ok("(endpoint \"a\" (link udp) (port 1502) (fault (kind restart) (delay-ms 250) (schedule (step (after-ms 10) (count 1))))) (endpoint \"b\" (port 1503) (fault (kind restart))) (device \"dev-1\" (id (modbus 1)) (endpoints \"a\" \"b\") (point \"holding-0\" (id (modbus (holding 0)))))");

	ASSERT_EQ(c.endpoints[0].faults.present, FAULT_BIT(FAULT_RESTART));
	ASSERT_EQ(c.endpoints[0].faults.by_kind[FAULT_RESTART].delay_ms, 250);
	ASSERT_EQ(c.endpoints[0].faults.by_kind[FAULT_RESTART].schedule_count, 1);
	ASSERT_EQ(c.endpoints[1].faults.by_kind[FAULT_RESTART].delay_ms, 0);
	ASSERT_EQ(c.endpoints[1].faults.by_kind[FAULT_RESTART].percent, 100);
	ASSERT_EQ(loaded.devices[0]->faults.present, 0);
}

TEST(ConfigSameFaultFormIsADeviceFaultOrRejectedInAServer)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind error) (code 2)))", NULL },
		{ "(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind restart)))", NULL },
		{ "(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind restart) (delay-ms 5)))",
		  "delay-ms is only valid for the restart of an endpoint" },
		{ "(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind drop) (delay-ms 5)))",
		  "delay-ms is only valid for kind delay and restart" },
		{ "(endpoint \"ep\") (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))) (fault (kind custom) (name \"x\") (delay-ms 5) (do (set-holding 0 1))))",
		  "delay-ms is not valid for kind custom" },
		{ "(endpoint \"ep\" (fault (kind error) (code 2))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
		  "an endpoint fault is one of delay, drop, disconnect, corrupt or restart" },
	};

	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigServerFaultErrorsAreReadable)
{
	static const struct cfg_case cases[] = {
		{ "(endpoint \"ep\" (fault (kind error) (code 2)))" DEV, "an endpoint fault is one of delay, drop, disconnect, corrupt or restart" },
		{ "(endpoint \"ep\" (fault (kind restart)))" DEV, NULL },
		{ "(endpoint \"ep\" (fault (kind restart) (delay-ms 250) (percent 10)))" DEV, NULL },
		{ "(endpoint \"ep\" (fault (kind restart) (delay-ms 60001)))" DEV, "between 0 and 60000" },
		{ "(endpoint \"ep\" (fault (kind restart) (delay-ms -1)))" DEV, "between 0 and 60000" },
		{ "(endpoint \"ep\" (fault (kind drop) (delay-ms 5)))" DEV, "delay-ms is only valid for kind delay and restart" },
		{ "(endpoint \"ep\" (fault (kind restart)) (fault (kind restart)))" DEV, "already has a (fault (kind restart)" },
		{ "(endpoint \"ep\" (link udp) (fault (kind restart)))" DEV, NULL },
		{ "(endpoint \"ep\" (link udp) (modbus rtu) (fault (kind restart) (delay-ms 5)))" DEV, NULL },
		{ "(endpoint \"ep\" (fault (kind sensor-disconnect)))" DEV, "an endpoint fault is one of" },
		{ "(endpoint \"ep\" (fault (kind custom) (name \"x\") (do (set-holding 0 1))))" DEV, "an endpoint fault is one of" },
		{ "(endpoint \"ep\" (fault (kind bogus)))" DEV, "bogus" },
		{ "(endpoint \"ep\" (fault))" DEV, "missing required option (kind" },
		{ "(endpoint \"ep\" (fault (kind drop)) (fault (kind drop)))" DEV, "already has a (fault (kind drop)" },
		{ "(endpoint \"ep\" (fault (kind corrupt) (mode register)))" DEV, "only (mode pdu) applies" },
		{ "(endpoint \"ep\" (fault (kind corrupt) (mode checksum)))" DEV, "only (mode pdu) applies" },
		{ "(endpoint \"ep\" (fault (kind delay)))" DEV, "missing required option (delay-ms" },
		{ "(endpoint \"ep\" (fault (kind delay) (delay-ms 0)))" DEV, "between" },
		{ "(endpoint \"ep\" (fault (kind delay) (delay-ms 60001)))" DEV, "between" },
		{ "(endpoint \"ep\" (fault (kind drop) (delay-ms 5)))" DEV, "delay-ms is only valid for kind delay" },
		{ "(endpoint \"ep\" (fault (kind drop) (code 2)))" DEV, "code is only valid for kind error" },
		{ "(endpoint \"ep\" (fault (kind drop) (name \"x\")))" DEV, "only valid for kind custom" },
		{ "(endpoint \"ep\" (fault (kind drop) (percent 101)))" DEV, "must be between 0 and 100" },
		{ "(endpoint \"ep\" (fault (kind drop) (percent -1)))" DEV, "must be between 0 and 100" },
		{ "(endpoint \"ep\" (fault (kind drop) (percent 5) (schedule (step (after-ms 0) (count 1)))))" DEV,
		  "percent cannot be combined with schedule" },
		{ "(endpoint \"ep\" (fault (kind drop) (schedule)))" DEV, "schedule needs at least one" },
		{ "(endpoint \"ep\" (fault (kind drop) (schedule (step (after-ms 0)))))" DEV, "missing required option (count" },
		{ "(endpoint \"ep\" (fault (kind drop) (schedule (step (after-ms 0) (count 0)))))" DEV, "count" },
		{ "(endpoint \"ep\" (fault (kind drop) (schedule (step (after-ms 90000000) (count 1)))))" DEV, "after-ms" },
		{ "(endpoint \"ep\" (fault (kind drop) (schedule (step (after-ms 0) (count 1)) (step (after-ms 0) (count 1))"
		  " (step (after-ms 0) (count 1)) (step (after-ms 0) (count 1)) (step (after-ms 0) (count 1))"
		  " (step (after-ms 0) (count 1)) (step (after-ms 0) (count 1)) (step (after-ms 0) (count 1))"
		  " (step (after-ms 0) (count 1)))))" DEV, "more than" },
		{ "(endpoint \"ep\" (fault (kind drop) (frob 1)))" DEV, "frob" },
		{ "(endpoint \"ep\" (fault (kind drop)) (fault (kind delay) (delay-ms 5)))" DEV, NULL },
	};

	run_cases(cases, ARRAY_COUNT(cases));
}

TEST(ConfigServerDisconnectNeedsConnections)
{
	char text[256];

	for (u32 i = 0; i < ARRAY_COUNT(SERVER_MODES); i++)
	{
		bool tcp_like = SERVER_MODES[i].transport == XPORT_TCP ||
				SERVER_MODES[i].transport == XPORT_RTU_TCP ||
				SERVER_MODES[i].transport == XPORT_ASCII_TCP;
		config_t	c = { 0 };
		char		err[256] = "";

		snprintf(text, sizeof(text), "(endpoint \"ep\" %s%s (fault (kind disconnect))) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
			 ts_transport_forms(SERVER_MODES[i].name), SERVER_MODES[i].path_option);
		if (tcp_like)
		{
			c = load_config_ok(text);
			ASSERT_EQ(c.endpoints[0].faults.present, FAULT_BIT(FAULT_DISCONNECT));
			continue;
		}
		ASSERT_FAILURE(ts_load_config_text(text, &c, err, sizeof(err)));
		ASSERT_MSG(strstr(err, "(fault (kind disconnect)) is not valid") != NULL, "%s: %s", text, err);
		ASSERT(strstr(err, SERVER_MODES[i].name) != NULL);
	}
	run_cases((const struct cfg_case[]){
		{ "(endpoint \"ep\" (link udp) (fault (kind disconnect)))" DEV, "not valid for transport udp" },
		{ "(endpoint \"ep\" (link udp) (modbus rtu) (fault (kind disconnect)))" DEV, "not valid for transport rtu-udp" },
		{ "(endpoint \"ep\" (link udp) (fault (kind drop)))" DEV, NULL },
		{ "(endpoint \"ep\" (link pty) (modbus rtu) (fault (kind corrupt)))" DEV, NULL },
	}, 4);
}

TEST(ConfigServerFaultsReachTheServer)
{
	const char*	server = NULL;
	elk_options_t	loaded;
	elk_fault_t	fault;
	char		text[512];
	char		metrics[32768];
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };
	u8		reply[11];
	u16		port = ts_free_port();
	int		fd = -1;

	snprintf(text, sizeof(text),
		 "(endpoint \"ep\" (port %u) (fault (kind drop) (schedule (step (after-ms 0) (count 1)))) (fault (kind delay) (delay-ms 7) (percent 100))) (device \"dev-3\" (id (modbus 3)) (point \"holding-0\" (id (modbus (holding 0))) (static 4660)))", port);
	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_TEXT, text, &loaded), ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 1);
	ASSERT_EQ(loaded.endpoints[0].fault_count, 2);
	fault = loaded.endpoints[0].faults[0];
	ASSERT_EQ(fault.kind, ELK_FAULT_DELAY);
	ASSERT_EQ(fault.delay_ms, 7);
	ASSERT_EQ(fault.percent, 100);
	fault = loaded.endpoints[0].faults[1];
	ASSERT_EQ(fault.kind, ELK_FAULT_DROP);
	ASSERT_EQ(fault.schedule_count, 1);
	ASSERT_EQ(ts_endpoint_create_from_config(ts_ctx, &loaded, &server), ELK_OK);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);

	/* The first reply is dropped by the schedule, the second is answered. */
	ASSERT(ts_mbap_send(fd, 3, 1, req, sizeof(req)));
	for (u64 end = os_now_ms() + 100; os_now_ms() < end;)
		(void)elk_step(ts_ctx, 1);
	ASSERT(ts_no_data(fd, 20));
	ASSERT(ts_mbap_send(fd, 3, 2, req, sizeof(req)));
	for (u64 end = os_now_ms() + 100; os_now_ms() < end;)
		(void)elk_step(ts_ctx, 1);
	ASSERT(ts_recv_exact(fd, reply, sizeof(reply), 100));
	ASSERT_EQ(reply[9], 0x12);
	ASSERT_EQ(elk_endpoint_metrics(ts_ctx, server, metrics, sizeof(metrics), NULL), ELK_OK);
	ASSERT(strstr(metrics, "elk_endpoint_faults_total{kind=\"drop\"} 1") != NULL);
	ASSERT(strstr(metrics, "elk_endpoint_faults_total{kind=\"delay\"} 1") != NULL);
}
