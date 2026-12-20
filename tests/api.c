/* Public C API (include/elk.h), driven in-process the way an embedding host would. */
#define _GNU_SOURCE
#include "api/elk_internal.h"
#include "device/device.h"
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "build_config.h"
#include "elk.h"
#include "modbus/ascii.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "proto/rtu_framer.h"
#include "os/os_time.h"
#include "util/result.h"
#include "util/transport.h"
#include "util/rng.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

/* The options initializers deliberately override their defaults, like vlib's ARENA_ALLOC. */
#pragma GCC diagnostic ignored "-Woverride-init"

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

/* A custom fault handler that does nothing. */
static elk_result_t
noop_fault(void* user, elk_t* ctx, const char* device, const char* point,
	   const elk_access_t* access, bool fired)
{
	(void)user;
	(void)ctx;
	(void)device;
	(void)point;
	(void)access;
	(void)fired;
	return ELK_OK;
}

/* Answers a user-defined function code with the request data. */
static void
echo_function(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	(void)user;
	(void)ctx;
	(void)device;
	memcpy(reply->data, call->payload.modbus.data, call->payload.modbus.size);
	reply->size = call->payload.modbus.size;
}

/* The point is named after its address, in a ring of buffers so that several calls can sit in one expression. */
static elk_point_t
holding(uint32_t address, double value)
{
	static char	names[16][24];
	static unsigned	next;
	char*		name = names[next++ % 16];

	snprintf(name, sizeof(names[0]), "holding-%u", address);
	return (elk_point_t){ .name = name,
		.ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, address), .type = ELK_TYPE_U16, .value.as_u16 = value };
}

/* Steps the endpoint until fd is readable. */
static bool
pump(elk_t* ctx, int fd)
{
	u64 deadline = os_now_ms() + 2000;

	while (os_now_ms() < deadline)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)elk_step(ctx, 1);
		if (poll(&pfd, 1, 0) > 0)
			return true;
	}
	return false;
}

TEST(ApiVersionAndDefaults)
{
	ASSERT_EQ(elk_version(), "0.0.1");
	elk_destroy(NULL);
}

TEST(ApiZeroedEndpointOptionsAreTheDefaults)
{
	elk_t*			ctx = ts_ctx;
	const char*		endpoint = NULL;
	elk_endpoint_t	o = { .name = "plc", .link.tcp.port = ts_free_port() };
	elk_endpoint_t	got;

	ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, "dev", "plc"), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(elk_get_endpoint_options(ctx, endpoint, &got), ELK_OK);
	ASSERT_EQ(got.link.kind, ELK_LINK_TCP);
	ASSERT_EQ(got.framing, ELK_FRAMING_MODBUS_MBAP);
	ASSERT_EQ(strcmp(got.link.tcp.address, "127.0.0.1"), 0);
	ASSERT_EQ(got.link.tcp.port, o.link.tcp.port);
	ASSERT_EQ(got.link.tcp.any_port, false);
	ASSERT_EQ(got.link.tcp.idle_timeout_ms, 0);
	ASSERT_EQ(got.link.tcp.tls.optional_client_certificate, false);
	ASSERT_EQ(got.link.tcp.tls.handshake_timeout_ms, 10000);
	ASSERT_EQ(got.http_port, 9102);
	ASSERT_EQ(elk_link_name(got.link.kind), "tcp");
	ASSERT_EQ(elk_framing_name(got.framing), "mbap");
	ASSERT_EQ(elk_link_name((elk_link_t)(ELK_LINK_FD + 1)), "");
}

TEST(ApiResultAndModeNames)
{
	elk_client_options_t	c = { 0 };
	elk_client_t*	client = NULL;

	ASSERT_EQ(result_name(ELK_OK), "ELK_OK");
	ASSERT_EQ(result_name(ELK_ERR_TIMEOUT), "ELK_ERR_TIMEOUT");
	ASSERT_EQ(result_name((elk_result_t)-1), "ELK_RESULT_UNKNOWN");
	ASSERT_EQ(result_name(ELK_ERR_NO_VALUE), "ELK_ERR_NO_VALUE");
	ASSERT_EQ(result_name(ELK_STOPPED), "ELK_STOPPED");
	ASSERT_EQ(result_name((elk_result_t)(ELK_STOPPED + 1)), "ELK_RESULT_UNKNOWN");
	ASSERT_EQ(transport_name(XPORT_TCP), "tcp");
	ASSERT_EQ(transport_name(XPORT_RTU_DEVICE), "rtu-device");
	ASSERT_EQ(transport_name(XPORT_RTU_UDP), "rtu-udp");
	ASSERT_EQ(transport_name(XPORT_MQTT), "mqtt");
	for (u32 i = 0; i <= XPORT_MQTT; i++)
		ASSERT_MSG(transport_name((transport_t)i)[0] != '\0', "mode %u has no name", i);
	ASSERT_EQ(transport_name((transport_t)(XPORT_MQTT + 1)), "");
	/* An endpoint-only mode is not a client transport. */
	c.link.kind = ELK_LINK_PTY; c.framing = ELK_FRAMING_MODBUS_RTU;
	ASSERT_EQ(elk_client_open(&c, &client), ELK_ERR_INVALID);
	ASSERT_EQ(client == NULL && strstr(elk_last_error(NULL), "cannot use") != NULL);
}

/* Which (link, framing) pairs exist, for an endpoint and for a client: MBAP is on TCP and UDP only, MQTT is on a
 * client's TCP link only, and a client has no PTY or fd link. */
TEST(ApiLinkAndFramingPairsAreChecked)
{
	static const struct
	{
		elk_link_t	link;
		elk_framing_t	framing;
		bool		endpoint;
		bool		client;
	} pairs[] = {
		{ ELK_LINK_TCP,    ELK_FRAMING_MODBUS_MBAP,  true,  true },
		{ ELK_LINK_TCP,    ELK_FRAMING_MODBUS_RTU,   true,  true },
		{ ELK_LINK_TCP,    ELK_FRAMING_MODBUS_ASCII, true,  true },
		{ ELK_LINK_TCP,    ELK_FRAMING_MQTT,         true,  true },
		{ ELK_LINK_UDP,    ELK_FRAMING_MODBUS_MBAP,  true,  true },
		{ ELK_LINK_UDP,    ELK_FRAMING_MODBUS_RTU,   true,  true },
		{ ELK_LINK_UDP,    ELK_FRAMING_MODBUS_ASCII, true,  true },
		{ ELK_LINK_UDP,    ELK_FRAMING_MQTT,         false, false },
		{ ELK_LINK_PTY,    ELK_FRAMING_MODBUS_MBAP,  false, false },
		{ ELK_LINK_PTY,    ELK_FRAMING_MODBUS_RTU,   true,  false },
		{ ELK_LINK_PTY,    ELK_FRAMING_MODBUS_ASCII, true,  false },
		{ ELK_LINK_PTY,    ELK_FRAMING_MQTT,         false, false },
		{ ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_MBAP,  false, false },
		{ ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_RTU,   true,  true },
		{ ELK_LINK_SERIAL, ELK_FRAMING_MODBUS_ASCII, true,  true },
		{ ELK_LINK_SERIAL, ELK_FRAMING_MQTT,         false, false },
		{ ELK_LINK_FD,     ELK_FRAMING_MODBUS_MBAP,  false, false },
		{ ELK_LINK_FD,     ELK_FRAMING_MODBUS_RTU,   true,  false },
		{ ELK_LINK_FD,     ELK_FRAMING_MODBUS_ASCII, true,  false },
		{ ELK_LINK_FD,     ELK_FRAMING_MQTT,         false, false },
	};

	/* a prefix, so the MQTT pair can be served as well as the Modbus ones */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1), ELK_MQTT("/d") } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "pair"), ELK_OK);
	for (u32 i = 0; i < ARRAY_COUNT(pairs); i++)
	{
		elk_endpoint_t		o = { .name = "pair", .framing = pairs[i].framing };
		elk_client_options_t	c = { .framing = pairs[i].framing };
		elk_client_t*		client = NULL;
		elk_result_t		result;

		o.link.kind = pairs[i].link;
		c.link.kind = pairs[i].link;
		if (pairs[i].link == ELK_LINK_SERIAL)
		{
			o.link.serial.path = "/dev/ttyUSB0";
			c.link.serial.path = "/dev/ttyUSB0";
		}
		if (pairs[i].link == ELK_LINK_FD)
			o.link.fd.fd = 0;
		test_case = elk_link_name(pairs[i].link);
		ASSERT_MSG((elk_endpoint_check(ts_ctx, &o) == ELK_OK) == pairs[i].endpoint, "endpoint %s %s: %s",
			   elk_link_name(pairs[i].link), elk_framing_name(pairs[i].framing), elk_last_error(ts_ctx));
		if (!pairs[i].endpoint)
			ASSERT(strstr(elk_last_error(ts_ctx), elk_framing_name(pairs[i].framing)) != NULL);
		result = elk_client_open(&c, &client);
		ASSERT_MSG((result == ELK_OK) == pairs[i].client, "client %s %s", elk_link_name(pairs[i].link),
			   elk_framing_name(pairs[i].framing));
		elk_client_close(client);
	}
	test_case = NULL;
	ASSERT_EQ(elk_link_name((elk_link_t)99), "");
	ASSERT_EQ(elk_framing_name((elk_framing_t)99), "");
}

TEST(ApiCharTimingIsValidated)
{
	elk_point_t		p = holding(0, 1);
	elk_endpoint_t	o = { 0 };

	ASSERT_EQ(!o.modbus.char_timing);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "ep"), ELK_OK);
	o.name = "ep";
	o.modbus.char_timing = true;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "RTU serial modes") != NULL);
	o.link.kind = ELK_LINK_PTY; o.framing = ELK_FRAMING_MODBUS_RTU;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "needs a baud") != NULL);
	o.link.serial.baud = 9600;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
}

TEST(ApiTuiIsValidated)
{
	static const uint32_t	values[] = { 0, 1, 9, 10, 1000, 60000, 60001 };

	for (size_t i = 0; i < sizeof(values) / sizeof(values[0]); i++)
		ASSERT_EQ(elk_set_tui(ts_ctx, values[i]) == ELK_OK,
			  (values[i] == 0 || (values[i] >= 10 && values[i] <= 60000)));
	ASSERT_EQ(elk_set_tui(ts_ctx, 5) == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "terminal UI") != NULL);
	ASSERT_EQ(elk_set_tui(NULL, 50), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_tui(ts_ctx, 0), ELK_OK);
}

TEST(ApiBuildCreatesDevicesPointsAndEndpoint)
{
	elk_t*			ctx = NULL;
	const elk_point_t	points[] = {
		holding(0, 42),
		{ .name = "input-3", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 3), .type = ELK_TYPE_U16, .value.as_u16 = 9 },
	};
	const char*		endpoints[] = { "ep" };
	const elk_device_t	device = {
		.name = "pump",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 7,
		.points = points,
		.point_count = ARRAY_COUNT(points),
		.endpoints = endpoints,
		.endpoint_count = ARRAY_COUNT(endpoints),
	};
	elk_endpoint_t	options = { .name = "ep", .link.tcp.any_port = true };
	const elk_options_t	opts = {
		.devices = &device,
		.device_count = 1,
		.endpoints = &options,
		.endpoint_count = 1,
	};
	elk_endpoint_t	actual;
	double			value;

	ASSERT_EQ(elk_build(&opts, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT(ctx != NULL);
	ASSERT_EQ(ts_device_count(ctx), 1);
	ASSERT_EQ(ts_endpoint_at(ctx, 0) != NULL);
	ASSERT_EQ(strcmp(ts_device_at(ctx, 0), "pump"), 0);
	ASSERT_EQ(strcmp(ts_device_endpoint_at(ctx, "pump", 0), "ep"), 0);
	ASSERT_EQ(ts_get_number(ctx, "pump", ELK_MODBUS_HOLDING, 0, &value), ELK_OK);
	ASSERT_EQ(value, 42);
	ASSERT_EQ(ts_get_number(ctx, "pump", ELK_MODBUS_INPUT, 3, &value), ELK_OK);
	ASSERT_EQ(value, 9);
	ASSERT_EQ(elk_get_endpoint_options(ctx, ts_endpoint_at(ctx, 0), &actual), ELK_OK);
	ASSERT(actual.link.tcp.port != 0);
}

TEST(ApiBuildAppliesDeviceFaults)
{
	elk_t*				ctx = NULL;
	static const elk_fault_t	faults[] = { { .kind = ELK_FAULT_DELAY, .percent = 100, .delay_ms = 10 } };
	const elk_device_t	device = {
		.name = "device",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 3,
		.faults = faults,
		.fault_count = ARRAY_COUNT(faults),
	};
	const elk_options_t	opts = { .devices = &device, .device_count = 1 };
	elk_fault_t		got;

	ASSERT_EQ(elk_build(&opts, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(ts_device_count(ctx), 1);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(ts_device_at(ctx, 0)), ELK_FAULT_DELAY, &got), ELK_OK);
	ASSERT_EQ(got.delay_ms, 10);
}

TEST(ApiBuildAppliesEndpointFaults)
{
	elk_t*				ctx = NULL;
	static const elk_fault_t	faults[] = { { .kind = ELK_FAULT_DELAY, .percent = 100, .delay_ms = 10 } };
	const char*			endpoint_ids[] = { "ep" };
	const elk_device_t	device = {
		.name = "device",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 3,
		.endpoints = endpoint_ids,
		.endpoint_count = ARRAY_COUNT(endpoint_ids),
	};
	elk_endpoint_t		endpoint = { 0 };
	const elk_options_t		opts = {
		.devices = &device,
		.device_count = 1,
		.endpoints = &endpoint,
		.endpoint_count = 1,
	};
	elk_fault_t			got;

	endpoint.name = "ep";
	endpoint.link.tcp.any_port = true;
	endpoint.faults = faults;
	endpoint.fault_count = ARRAY_COUNT(faults);
	ASSERT_EQ(elk_build(&opts, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT(elk_get_fault(ctx, TS_ENDPOINT(ts_endpoint_at(ctx, 0)), ELK_FAULT_DELAY, &got) == ELK_OK);
	ASSERT_EQ(got.delay_ms, 10);
}

TEST(ApiBuildNamesAnInvalidEndpointFault)
{
	elk_t*				ctx = NULL;
	static const elk_fault_t	faults[] = { { .kind = ELK_FAULT_ERROR, .percent = 100, .modbus_exception = 4 } };
	const char*			endpoint_ids[] = { "ep" };
	const elk_device_t	device = {
		.name = "device",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 3,
		.endpoints = endpoint_ids,
		.endpoint_count = ARRAY_COUNT(endpoint_ids),
	};
	elk_endpoint_t		endpoint = { 0 };
	const elk_options_t		opts = {
		.devices = &device,
		.device_count = 1,
		.endpoints = &endpoint,
		.endpoint_count = 1,
	};

	endpoint.name = "ep";
	endpoint.link.tcp.any_port = true;
	endpoint.faults = faults;
	endpoint.fault_count = ARRAY_COUNT(faults);
	ASSERT_EQ(elk_build(&opts, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "endpoints[ep]: faults[0]") != NULL);
}

TEST(ApiBuildCheckOnlyOpensNoEndpoint)
{
	elk_t*				first = NULL;
	elk_t*				ctx = NULL;
	static const elk_fault_t	bad[] = { { .kind = ELK_FAULT_ERROR, .percent = 100, .modbus_exception = 4 } };
	const char*			endpoint_ids[] = { "ep" };
	const elk_device_t	device = {
		.name = "device",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 3,
		.endpoints = endpoint_ids,
		.endpoint_count = ARRAY_COUNT(endpoint_ids),
	};
	elk_endpoint_t		endpoint = { .name = "ep", .link.tcp.port = (uint16_t)ts_free_port() };
	elk_options_t			opts = {
		.devices = &device,
		.device_count = 1,
		.endpoints = &endpoint,
		.endpoint_count = 1,
	};

	/* The first build takes the port: a second build of the same endpoint cannot listen. */
	ASSERT_EQ(elk_build(&opts, &first), ELK_OK);
	DEFER(ts_defer_destroy, &first);
	ASSERT_EQ(elk_build(&opts, &ctx), ELK_ERR_LISTEN);
	ASSERT(ctx == NULL);

	/* Checked only, it passes, and the context holds the device but no endpoint. */
	opts.check_only = true;
	ASSERT_EQ(elk_build(&opts, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(ts_device_count(ctx), 1);
	ASSERT(ts_endpoint_at(ctx, 0) == NULL);

	/* The checks are those of elk_endpoint_check(): a fault that does not apply still fails. */
	endpoint.faults = bad;
	endpoint.fault_count = ARRAY_COUNT(bad);
	{
		elk_t*	failed = NULL;

		ASSERT_EQ(elk_build(&opts, &failed), ELK_ERR_INVALID);
		ASSERT(failed == NULL);
		ASSERT(strstr(elk_last_error(NULL), "endpoints[ep]") != NULL);
	}
}

TEST(ApiEndpointCreateAppliesFaults)
{
	const char*			endpoint = NULL;
	static const elk_fault_t	faults[] = { { .kind = ELK_FAULT_DELAY, .percent = 100, .delay_ms = 10 } };
	elk_endpoint_t		options = { .name = "ep", .link.tcp.any_port = true,
						    .faults = faults, .fault_count = ARRAY_COUNT(faults) };
	elk_fault_t			got;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "device", .ids = { ELK_MODBUS_UNIT(3) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "device", "ep"), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &options, &endpoint), ELK_OK);
	ASSERT(endpoint != NULL);
	ASSERT(elk_get_fault(ts_ctx, TS_ENDPOINT(endpoint), ELK_FAULT_DELAY, &got) == ELK_OK);
	ASSERT_EQ(got.delay_ms, 10);
}

TEST(ApiDeviceWithoutUnitIdSimulatesButNoEndpointServesIt)
{
	const char*			endpoint = NULL;
	elk_device_info_t		info;
	elk_endpoint_t		options = { .name = "ep", .link.tcp.any_port = true };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "pump" }), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "pump", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].protocol, ELK_PROTOCOL_NONE);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "pump", "ep"), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "no unit id") != NULL);

	/* So no endpoint can ever serve it. */
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &options, &endpoint), ELK_ERR_INVALID);
	ASSERT(endpoint == NULL);
	ASSERT(strstr(elk_last_error(ts_ctx), "no device is assigned") != NULL);

	/* A second device without a unit id does not conflict with the first. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "pump-2" }), ELK_OK);
}

TEST(ApiListNamesTheDevicesAndCountsPastTheBuffer)
{
	const char*	names[2];
	elk_list_t	list = { .names = names, .capacity = 2 };

	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, NULL, &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)0);
	for (int i = 1; i <= 3; i++)
	{
		char	name[8];

		snprintf(name, sizeof(name), "d%d", i);
		ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = name, .ids = { ELK_MODBUS_UNIT((uint32_t)i) } }), ELK_OK);
	}
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, NULL, &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)3);			/* the buffer holds two, the count says three */
	ASSERT_EQ(strcmp(names[0], "d1") == 0 && strcmp(names[1], "d2") == 0);
	list = (elk_list_t){ 0 };				/* no buffer only counts */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, NULL, &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)3);
	list = (elk_list_t){ .capacity = 1 };			/* a capacity without an array */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, NULL, &list), ELK_ERR_INVALID);
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, "d1", &list), ELK_ERR_INVALID);
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, NULL, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_list(ts_ctx, (elk_object_kind_t)99, NULL, &list), ELK_ERR_INVALID);
}

TEST(ApiWriteAsClientEncodesThePointAndHostOwnedClaimsIt)
{
	elk_point_t	f = { .name = "flow", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_F32 };
	elk_point_t	text = { .name = "label", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_STRING,
				 .length = 2, .text = "ab" };
	elk_point_t	coil = { .name = "run", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL };
	elk_point_t	unmapped = { .name = "hidden", .type = ELK_TYPE_U16 };
	elk_point_t	owned = holding(30, 1);
	elk_value_t	value;
	uint16_t	regs[2];
	char		buffer[8];

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &f), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &text), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &coil), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &unmapped), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &owned), ELK_OK);

	/* As a client: the point is encoded into its two registers, and the decoded read gives it back. */
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "flow", &ELK_F32(1.5f), ELK_WRITE_AS_CLIENT), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 10, 2, regs), ELK_OK);
	ASSERT_EQ(regs[0] == 0x3FC0 && regs[1] == 0);
	value = (elk_value_t){ 0 };
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", "flow", &value), ELK_OK);
	ASSERT_EQ(value.value.as_f32 == 1.5f);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "run", &ELK_BOOL(true), ELK_WRITE_AS_CLIENT), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "dev", ELK_MODBUS_COIL, 0, 1, regs), ELK_OK);
	ASSERT_EQ(regs[0], 1);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "label", &ELK_TEXT("xy"), ELK_WRITE_AS_CLIENT), ELK_OK);
	value = (elk_value_t){ .text = buffer, .text_capacity = sizeof(buffer) };
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", "label", &value), ELK_OK);
	ASSERT_EQ(buffer, "xy");
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "label", &ELK_TEXT("xyz12"), ELK_WRITE_AS_CLIENT), ELK_ERR_INVALID);	/* too long */
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "hidden", &ELK_U16(3), ELK_WRITE_AS_CLIENT), ELK_ERR_INVALID);	/* no mapping */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "no Modbus mapping") != NULL);

	/* Host-owned: the point is claimed, and a write as a client is refused from then on. */
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "holding-30", &ELK_U16(7), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "holding-30", &ELK_U16(8), ELK_WRITE_AS_CLIENT), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "hidden", &ELK_U16(3), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "nope", &ELK_U16(3), ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);

	/* Release: the pin is undone, the point is writable again and back at its initial value. */
	{
		elk_point_info_t	info = { 0 };

		ASSERT_EQ(elk_point_info(ts_ctx, "dev", "holding-30", &info), ELK_OK);
		ASSERT_EQ(info.pinned, true);
		ASSERT_EQ(elk_device_release(ts_ctx, "dev", "holding-30"), ELK_OK);
		ASSERT_EQ(elk_point_info(ts_ctx, "dev", "holding-30", &info), ELK_OK);
		ASSERT_EQ(info.pinned, false);
		ASSERT_EQ(elk_device_write(ts_ctx, "dev", "holding-30", &ELK_U16(8), ELK_WRITE_AS_CLIENT), ELK_OK);
		ASSERT_EQ(elk_device_release(ts_ctx, "dev", "holding-30"), ELK_ERR_INVALID);	/* not pinned any more */
		ASSERT_EQ(strstr(elk_last_error(ts_ctx), "not pinned") != NULL);
		ASSERT_EQ(elk_device_release(ts_ctx, "dev", "nope"), ELK_ERR_INVALID);
		ASSERT_EQ(elk_device_release(ts_ctx, "nope", "holding-30"), ELK_ERR_INVALID);
		ASSERT_EQ(elk_device_release(ts_ctx, "dev", NULL), ELK_ERR_INVALID);
	}
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "flow", &ELK_F32(2.0f), (elk_write_mode_t)9), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", "flow", NULL, ELK_WRITE_AS_CLIENT), ELK_ERR_INVALID);
}

TEST(ApiListRefusesAScopeThatDoesNotFitTheKind)
{
	const char*	names[4];
	elk_list_t	list = { .names = names, .capacity = 4 };

	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_ENDPOINT, "nope", &list), ELK_ERR_INVALID);	/* no such device */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_DEVICE, "nope", &list), ELK_ERR_INVALID);	/* no such endpoint */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_REMOTE, "nope", &list), ELK_ERR_INVALID);	/* remotes have no scope */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_ENDPOINT, NULL, &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)0);
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_REMOTE, NULL, &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)0);
}

TEST(ApiListNamesThePointsAndCustomFaultsOfADevice)
{
	const char*		names[4];
	elk_list_t		list = { .names = names, .capacity = 4 };
	elk_point_t		point = { 0 };
	elk_custom_fault_t	fault = { 0 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	point = holding(3, 7);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &point), ELK_OK);
	point = (elk_point_t){ .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 9), .type = ELK_TYPE_U16 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &point), ELK_ERR_INVALID);	/* a point needs a name */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_POINT, "dev", &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)1);			/* only the one point was added */
	ASSERT_EQ(strcmp(names[0], "holding-3"), 0);
	elk_point_info_t info;

	ASSERT_EQ(elk_point_info(ts_ctx, "dev", "holding-3", &info), ELK_OK);
	ASSERT_EQ(info.point.ids[0].address, 3);
	ASSERT_EQ(info.driver, ELK_POINT_DRIVER_KIND);
	ASSERT_EQ(elk_point_info(ts_ctx, "dev", "nope", &info), ELK_ERR_INVALID);
	ASSERT_EQ(elk_point_info(ts_ctx, "dev", NULL, &info), ELK_ERR_INVALID);
	ASSERT_EQ(elk_point_info(ts_ctx, "dev", "holding-3", NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_point_info(ts_ctx, "other", "holding-3", &info), ELK_ERR_INVALID);
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_POINT, NULL, &list), ELK_ERR_INVALID);	/* a point list needs its device */
	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_POINT, "other", &list), ELK_ERR_INVALID);

	ASSERT_EQ(elk_list(ts_ctx, ELK_OBJECT_CUSTOM_FAULT, "dev", &list), ELK_OK);
	ASSERT_EQ(list.count, (size_t)0);
	fault.name = "boom";
	fault.fn = NULL;
	ASSERT_EQ(elk_custom_fault_info(ts_ctx, "dev", "boom", &fault), ELK_ERR_INVALID);
	ASSERT_EQ(elk_custom_fault_info(ts_ctx, "dev", NULL, &fault), ELK_ERR_INVALID);
}

TEST(ApiDeviceIdsAreTaggedAndInAnyOrder)
{
	elk_device_info_t	info;

	/* An entry with no protocol is skipped, and the order of the others does not matter. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "pump", .ids = { { 0 }, ELK_MQTT("/plant"), ELK_MODBUS_UNIT(9) } }), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "pump", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].protocol, ELK_PROTOCOL_MODBUS);
	ASSERT_EQ(info.ids[0].address, 9);
	ASSERT_EQ(info.ids[1].protocol, ELK_PROTOCOL_MQTT);
	ASSERT_EQ(strcmp(info.ids[1].mqtt, "/plant"), 0);
	ASSERT_EQ(info.ids[2].protocol, ELK_PROTOCOL_NONE);

	/* Unit 0 is a unit id, not "none". */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "zero", .ids = { ELK_MODBUS_UNIT(0) } }), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "zero", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].protocol, ELK_PROTOCOL_MODBUS);
	ASSERT_EQ(info.ids[0].address, 0);
}

TEST(ApiZeroedPointIsUnmappedAndZeroedTargetHasNoId)
{
	elk_point_t	point = { 0 };
	elk_target_t	target = { 0 };
	elk_value_t	value = { 0 };
	elk_client_t*	client = NULL;
	elk_client_options_t options = { 0 };

	/* No id: the point keeps its value in itself, and a Modbus on_read needs a mapping. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	point.name = "kept";
	point.value.as_u16 = 7;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &point), ELK_OK);
	ASSERT(ts_point_at(ts_ctx, "d", 0, &point));
	ASSERT_EQ(point.ids[0].protocol, ELK_PROTOCOL_NONE);
	ASSERT_EQ(elk_device_read(ts_ctx, "d", "kept", &value), ELK_OK);
	ASSERT_EQ(value.value.as_u16, 7);

	/* A zeroed target names no value, whatever the protocol. */
	ASSERT_EQ(elk_client_open(&options, &client), ELK_OK);
	DEFER(ts_defer_client_close, &client);
	target.device = ELK_MODBUS_UNIT(1);
	ASSERT_EQ(elk_client_read(client, &target, &value), ELK_ERR_INVALID);
	ASSERT(strstr(elk_client_last_error(client), "no Modbus id") != NULL);
}

TEST(ApiEndpointCreateRejectsAnInvalidFault)
{
	const char*			endpoint = NULL;
	static const elk_fault_t	faults[] = { { .kind = ELK_FAULT_ERROR, .percent = 100, .modbus_exception = 4 } };
	elk_endpoint_t		options = { .name = "ep", .link.tcp.any_port = true,
						    .faults = faults, .fault_count = ARRAY_COUNT(faults) };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "device", .ids = { ELK_MODBUS_UNIT(3) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "device", "ep"), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &options, &endpoint), ELK_ERR_INVALID);
	ASSERT(endpoint == NULL);
	ASSERT(strstr(elk_last_error(ts_ctx), "faults[0]") != NULL);
	options.faults = NULL;	/* the failed endpoint released its slot */
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &options, &endpoint), ELK_OK);
}

TEST(ApiBuildNamesTheFailingEntry)
{
	elk_point_t	points[] = { holding(0, 1), holding(0, 2) };
	const elk_device_t	device = {
		.name = "boiler",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 1,
		.points = points,
		.point_count = ARRAY_COUNT(points),
	};
	const elk_options_t	opts = { .devices = &device, .device_count = 1 };
	elk_t*		ctx = NULL;

	points[1].name = "temperature";
	ASSERT_EQ(elk_build(&opts, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "devices[boiler].points[temperature]") != NULL);
}

TEST(ApiBuildRejectsInvalidDescriptions)
{
	elk_t*			ctx = (elk_t*)1;
	const elk_options_t	empty = { 0 };
	const elk_options_t	bad_tui = { .tui_ms = 9 };
	elk_device_t	device = { 0 };
	const elk_options_t	missing_points = { .devices = &device, .device_count = 1 };

	ASSERT_EQ(elk_build(&empty, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_build(NULL, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT_EQ(elk_build(&bad_tui, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	device.point_count = 1;
	ASSERT_EQ(elk_build(&missing_points, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "devices[0].point_count") != NULL);
}

/* Runs elk_build() on `opts` and checks it fails with `fragment` in the message. */
static void
build_fails_with(const elk_options_t* opts, const char* fragment)
{
	elk_t*	ctx = NULL;

	ASSERT_EQ(elk_build(opts, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT_MSG(strstr(elk_last_error(NULL), fragment) != NULL, "expected '%s', got: %s",
		   fragment, elk_last_error(NULL));
}

TEST(ApiBuildDeclaresDeviceData)
{
	elk_t*				ctx = NULL;
	static const uint16_t		words[] = { 11, 12 };
	static const uint8_t		bytes[] = { 0xAB, 0xCD };
	static const elk_modbus_file_record_t	record = { .file = 4, .record = 7, .count = 2, .values = words };
	static const elk_modbus_fifo_t		fifo = { .address = 100, .count = 2, .values = words };
	static const elk_modbus_canopen_object_t object = { .node = 1, .index = 0x1000, .size = 2, .data = bytes };
	static const elk_modbus_id_object_t	ids[] = {
		{ .id = 0x81, .value = "second" },
		{ .id = ELK_MODBUS_ID_VENDOR_NAME, .value = "acme" },
		{ .id = 0x80, .value = "first" },
	};
	const elk_device_t	device = {
		.name = "d",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 1,
		.modbus.file_records = &record,
		.modbus.file_record_count = 1,
		.modbus.fifos = &fifo,
		.modbus.fifo_count = 1,
		.modbus.canopen_objects = &object,
		.modbus.canopen_object_count = 1,
		.modbus.device_id_objects = ids,
		.modbus.device_id_object_count = ARRAY_COUNT(ids),
		.modbus.server_id_additional_data = bytes,
		.modbus.server_id_additional_data_size = 2,
		.modbus.com_event_log = bytes,
		.modbus.com_event_log_count = 2,
		.modbus.server_id = 42,
		.modbus.has_run_indicator = true,
		.modbus.exception_status = 5,
		.modbus.com_status = 0xFFFF,
	};
	const elk_options_t		desc = { .devices = &device, .device_count = 1 };
	uint16_t			read[2] = { 0 };
	uint8_t				data[2] = { 0 };

	ASSERT_MSG(elk_build(&desc, &ctx) == ELK_OK, "%s", elk_last_error(NULL));
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_device_read_file_records(ctx, ts_device_at(ctx, 0), 4, 7, 2, read), ELK_OK);
	ASSERT_EQ(read[1], 12);
	ASSERT_EQ(elk_device_read_canopen(ctx, ts_device_at(ctx, 0), 1, 0x1000, 0, 0, 2, data), ELK_OK);
	ASSERT_EQ(data[1], 0xCD);
	{
		const device_t*	dev = find_device_named(ctx, ts_device_at(ctx, 0));

		ASSERT_EQ(dev->server_id, 42);
		ASSERT_EQ(dev->run_indicator, 0);
		ASSERT_EQ(dev->server_id_additional_data_size, 2);
		ASSERT_EQ(dev->com_event_log_count, 2);
		ASSERT_EQ(dev->exception_status, 5);
		ASSERT_EQ(dev->com_status, 0xFFFF);
		ASSERT(strcmp(dev->device_id[ELK_MODBUS_ID_VENDOR_NAME], "acme") == 0);
		/* Extended objects are kept in id order, whatever order they are listed in. */
		ASSERT_EQ(dev->extended_id_count, 2);
		ASSERT_EQ(dev->extended_id[0].id, 0x80);
	}
}

TEST(ApiBuildNamesInvalidDeviceData)
{
	static const elk_modbus_id_object_t	twice[] = { { .id = 0, .value = "a" }, { .id = 0, .value = "b" } };
	static const elk_modbus_id_object_t	range = { .id = 7, .value = "a" };
	static const elk_modbus_fifo_t		fifos[] = { { .address = 1 }, { .address = 1 } };
	elk_device_t		device = { .name = "d", .modbus.device_id_objects = twice, .modbus.device_id_object_count = 2 };
	const elk_options_t		desc = { .devices = &device, .device_count = 1 };

	build_fails_with(&desc, "devices[d].device_id_objects[1]");
	device.modbus.device_id_objects = &range;
	device.modbus.device_id_object_count = 1;
	build_fails_with(&desc, "devices[d].device_id_objects[0]");
	device = (elk_device_t){ .name = "d", .modbus.fifos = fifos, .modbus.fifo_count = 2 };
	build_fails_with(&desc, "devices[d].fifos[1]");
	device = (elk_device_t){ .name = "d", .modbus.com_event_log_count = 1 };
	build_fails_with(&desc, "devices[d].com_event_log_count");
}

/* elk_build() applies the checks a config applies (#199). */
TEST(ApiBuildAppliesTheChecksOfAConfig)
{
	const char*		endpoints[] = { "ep", "ep-typo" };
	elk_point_t		points[2] = { holding(0, 1), holding(1, 2) };
	elk_custom_fault_t	faults[2] = { 0 };
	elk_device_t	devices[2] = {
		{ .name = "a", .ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 1, .endpoints = endpoints, .endpoint_count = 1 },
		{ .name = "b", .ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 2, .endpoints = endpoints, .endpoint_count = 1 },
	};
	elk_endpoint_t	endpoint = { .name = "ep", .link.tcp.any_port = true };
	elk_options_t		opts = { .devices = devices, .device_count = 2, .endpoints = &endpoint,
					 .endpoint_count = 1 };

	/* A mistyped endpoint name of a device whose endpoint serves another device. */
	devices[1].endpoints = &endpoints[1];
	build_fails_with(&opts, "devices[b].endpoints[ep-typo]: no endpoint of the description has this id");
	devices[1].endpoints = endpoints;

	/* Unit 0 and 248-255 on an RTU endpoint; a zeroed device is unit 0. */
	endpoint.link.kind = ELK_LINK_PTY; endpoint.framing = ELK_FRAMING_MODBUS_RTU;
	devices[0].ids[0].protocol = ELK_PROTOCOL_MODBUS;
	devices[0].ids[0].address = 0;
	build_fails_with(&opts, "device 'a': unit id 0 is not valid for rtu-pty");
	devices[0].ids[0].protocol = ELK_PROTOCOL_MODBUS;
	devices[0].ids[0].address = 248;
	build_fails_with(&opts, "device 'a': unit id 248 is not valid");
	devices[0].ids[0].protocol = ELK_PROTOCOL_MODBUS;
	devices[0].ids[0].address = 1;
	endpoint.link.kind = ELK_LINK_TCP; endpoint.framing = ELK_FRAMING_MODBUS_MBAP;

	/* Two custom faults with one name. */
	faults[0].name = "cf";
	faults[1].name = "cf";
	faults[0].fn = noop_fault;
	faults[1].fn = noop_fault;
	devices[0].custom_faults = faults;
	devices[0].custom_fault_count = 2;
	build_fails_with(&opts, "devices[a].custom_faults[1]: custom_faults[0] has the same name 'cf'");
	devices[0].custom_fault_count = 0;

	/* Duplicate point names or topics, a topic without a device prefix, a name outside the charset. */
	devices[0].points = points;
	devices[0].point_count = 2;
	points[0].name = "level";
	points[1].name = "level";
	build_fails_with(&opts, "another point of the device has this name");
	points[1].name = "Level";
	build_fails_with(&opts, "point name must be 1 to 63 lowercase letters, digits or '-'");
	points[1].name = "flow";
	points[0].ids[1] = ELK_MQTT("/t");
	points[1].ids[1] = ELK_MQTT("/t");
	devices[0].ids[1] = ELK_MQTT("/a");
	build_fails_with(&opts, "another point of the device publishes this mqtt topic");
	points[1].ids[1] = ELK_MQTT(NULL);
	devices[0].ids[1] = ELK_MQTT(NULL);
	build_fails_with(&opts, "the point has an mqtt topic but the device has no mqtt prefix");
	devices[0].ids[1] = ELK_MQTT("/a");

	/* What is left is valid, and any_unit on devices of two separate endpoints is too. */
	{
		elk_t*			ctx = NULL;
		elk_endpoint_t	two[2] = {
			(elk_endpoint_t){ .name = "ep", .link.tcp.any_port = true },
			(elk_endpoint_t){ .name = "ep-typo", .link.tcp.any_port = true },
		};

		devices[0].modbus.any_unit = true;
		devices[1].modbus.any_unit = true;
		devices[1].endpoints = &endpoints[1];
		opts.endpoints = two;
		opts.endpoint_count = 2;
		ASSERT_MSG(elk_build(&opts, &ctx) == ELK_OK, "%s", elk_last_error(NULL));
		DEFER(ts_defer_destroy, &ctx);
	}
	devices[1].endpoints = endpoints;
	opts.endpoints = &endpoint;
	opts.endpoint_count = 1;
	build_fails_with(&opts, "devices[b].endpoints[ep]: devices 'a' and 'b' both answer every unit id on endpoint 'ep'");
}

#ifndef _WIN32	/* PTY mode does not exist on Windows */
/* Two serial endpoints cannot open one serial device (#199). */
TEST(ApiEndpointRejectsASerialDeviceInUse)
{
	const char*		pty = NULL;
	const char*		serial = NULL;
	elk_endpoint_t	o = { 0 };
	char			path[256];

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "pty"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "one"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "two"), ELK_OK);
	o.name = "pty";
	o.link.kind = ELK_LINK_PTY; o.framing = ELK_FRAMING_MODBUS_RTU;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &pty), ELK_OK);
	snprintf(path, sizeof(path), "%s", elk_endpoint_pty_name(ts_ctx, pty));
	o.name = "one";
	o.link.kind = ELK_LINK_SERIAL; o.framing = ELK_FRAMING_MODBUS_RTU;
	o.link.serial.path = path;
	o.link.serial.baud = 9600;
	ASSERT_MSG(ts_endpoint_create(ts_ctx, &o, &serial) == ELK_OK, "%s", elk_last_error(ts_ctx));
	o.name = "two";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "endpoints 'one' and 'two' both use the serial device") != NULL);
}
#endif

TEST(ApiBuildDeclaresRemotes)
{
	elk_t*			ctx = NULL;
	elk_client_options_t	options = { .link.tcp.port = 4242 };
	elk_remote_t	remote = { 0 };
	const elk_options_t	desc = { .remotes = &remote, .remote_count = 1 };
	elk_remote_info_t	info;

	remote.name = "plc";
	remote.options = options;
	remote.device = ELK_MODBUS_UNIT(3);
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(ts_remote_count(ctx), 1);
	ASSERT_EQ(elk_remote_info(ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.device.address, 3);
}

TEST(ApiBuildDeclaresAGateway)
{
	elk_t*				ctx = NULL;
	elk_client_options_t		options = { .link.tcp.port = 4242 };
	elk_remote_t		remote = { .name = "plc", .options = options, .device = ELK_MODBUS_UNIT(1) };
	const elk_device_t	device = {
		.name = "gw",
		.modbus.gateway = { .remote = "plc", .unit = 7 },
	};
	const elk_options_t		desc = {
		.devices = &device,
		.device_count = 1,
		.remotes = &remote,
		.remote_count = 1,
	};
	elk_device_info_t		info;

	ASSERT_EQ(elk_build(&desc, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_device_info(ctx, ts_device_at(ctx, 0), &info), ELK_OK);
	ASSERT(info.modbus.gateway.remote != NULL && strcmp(info.modbus.gateway.remote, "plc") == 0);
	ASSERT_EQ(info.modbus.gateway.unit, 7);
}

TEST(ApiBuildNamesAnInvalidGateway)
{
	elk_t*				ctx = NULL;
	elk_device_t		device = { .name = "gw", .modbus.gateway = { .remote = "nope" } };
	const elk_options_t		desc = { .devices = &device, .device_count = 1 };

	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "devices[gw].gateway") != NULL);
}

TEST(ApiBuildDeclaresFunctionCodes)
{
	elk_t*				ctx = NULL;
	static const elk_function_t	functions[] = { { .name = "echo", .id.modbus = 0x64, .fn = echo_function } };
	const elk_device_t	device = {
		.name = "d",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 1,
		.functions = functions,
		.function_count = ARRAY_COUNT(functions),
	};
	const elk_options_t		desc = { .devices = &device, .device_count = 1 };
	elk_device_info_t		info;

	ASSERT_EQ(elk_build(&desc, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(elk_device_info(ctx, ts_device_at(ctx, 0), &info), ELK_OK);
	ASSERT_EQ(info.function_count, 1);
	ASSERT_EQ(info.functions[0].id.modbus, 0x64);
	ASSERT_EQ(strcmp(info.functions[0].name, "echo"), 0);
}

TEST(ApiBuildNamesAnInvalidFunction)
{
	elk_t*				ctx = NULL;
	static const elk_function_t	functions[] = { { .name = "fc", .id.modbus = 0x03, .fn = echo_function } };	/* built in */
	const elk_device_t	device = {
		.name = "d",
		.functions = functions,
		.function_count = ARRAY_COUNT(functions),
	};
	const elk_options_t		desc = { .devices = &device, .device_count = 1 };

	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "devices[d].functions[0]") != NULL);
}

TEST(ApiBuildDeclaresCustomFaults)
{
	elk_t*			ctx = NULL;
	elk_custom_fault_t	fault = { 0 };
	elk_custom_fault_t	got;
	const elk_device_t device = {
		.name = "d",
		.ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].address = 1,
		.custom_faults = &fault,
		.custom_fault_count = 1,
	};
	const elk_options_t	desc = { .devices = &device, .device_count = 1 };

	fault.name = "cf";
	fault.fn = noop_fault;
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(ts_custom_fault_count(ctx, ts_device_at(ctx, 0)), 1);
	ASSERT(ts_custom_fault_at(ctx, ts_device_at(ctx, 0), 0, &got));
	ASSERT_EQ(strcmp(got.name, "cf"), 0);
}

TEST(ApiBuildNamesAnInvalidCustomFault)
{
	elk_t*			ctx = NULL;
	elk_custom_fault_t	fault = { 0 };	/* no handler */
	const elk_device_t device = {
		.name = "d",
		.custom_faults = &fault,
		.custom_fault_count = 1,
	};
	const elk_options_t	desc = { .devices = &device, .device_count = 1 };

	fault.name = "cf";
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "devices[d].custom_faults[0]") != NULL);
}

TEST(ApiBuildNamesAnInvalidRemote)
{
	elk_t*			ctx = NULL;
	elk_client_options_t	options = { .link.tcp.port = 4242 };
	elk_remote_t	remote = { 0 };
	const elk_options_t	desc = { .remotes = &remote, .remote_count = 1 };

	remote.name = "plc";
	remote.options = options;
	remote.device = ELK_MODBUS_UNIT(0);	/* unit 0 addresses no PLC */
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "remotes[plc]") != NULL);
	remote.device = ELK_MODBUS_UNIT(1);
	remote.name = NULL;
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "remotes[0].name") != NULL);
}

/* A failing point is named by its name, with or without a topic, however long (#200). */
TEST(ApiBuildNamesAFailingPointByName)
{
	elk_t*			ctx = NULL;
	char			name[64];
	elk_point_t		points[2] = { holding(0, 1), holding(0, 1) };
	elk_device_t	device = { .points = points, .point_count = 2 };
	const elk_options_t	desc = { .devices = &device, .device_count = 1 };

	memset(name, 'a', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	device.name = "boiler";
	points[0].name = "first";
	points[1].name = name;
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "devices[boiler].points[") != NULL);
	ASSERT(strstr(elk_last_error(NULL), name) != NULL);
	ASSERT(strstr(elk_last_error(NULL), "address") != NULL);

	points[1].name = NULL;
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "devices[boiler].points[1]") != NULL);

	points[0].name = "first";
	points[1] = holding(1, 1);
	points[1].name = "second";
	points[1].ids[1] = ELK_MQTT("topic");
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "devices[boiler].points[second]") != NULL);
}

#if !WITH_TLS
/* A remote the build cannot support reports ELK_ERR_UNSUPPORTED, not ELK_ERR_INVALID (#200). */
TEST(ApiBuildKeepsTheCodeOfAFailedRemote)
{
	elk_t*			ctx = NULL;
	elk_client_options_t	options = { .link.tcp.port = 4242, .link.tcp.tls.enabled = true };
	elk_remote_t	remote = { .name = "plc", .device = ELK_MODBUS_UNIT(1) };
	const elk_options_t	desc = { .remotes = &remote, .remote_count = 1 };

	remote.options = options;
	ASSERT_EQ(elk_build(&desc, &ctx), ELK_ERR_UNSUPPORTED);
	ASSERT(ctx == NULL);
	ASSERT(strstr(elk_last_error(NULL), "remotes[plc]") != NULL);
}
#endif

/* Addresses near UINT32_MAX must not wrap the range checks (#209). */
TEST(ApiAddressesNearUint32MaxAreRejected)
{
	elk_point_t	p;
	uint16_t	words[2] = { 1, 1 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	p = holding(0, 42);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &p), ELK_OK);

	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "d", ELK_MODBUS_HOLDING, 0xFFFFFFFFu, 2, words), ELK_ERR_INVALID);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "d", ELK_MODBUS_HOLDING, 0xFFFFFFFFu, 1, words), ELK_ERR_INVALID);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "d", ELK_MODBUS_HOLDING, 1, 0xFFFFFFFFu, words), ELK_ERR_INVALID);
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "d", ELK_MODBUS_HOLDING, 0xFFFFFFFFu, 2, words), ELK_ERR_INVALID);
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "d", ELK_MODBUS_HOLDING, 0xFFFFFFFEu, 2, words), ELK_ERR_INVALID);
	for (uint32_t address = 0xFFFFFFFEu; address != 0; address++)
	{
		p = (elk_point_t){ .name = "pt2", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, address),
				   .type = ELK_TYPE_U32 };
		ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &p), ELK_ERR_INVALID);
	}
	p = (elk_point_t){ .name = "pt3", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 65535),
			   .type = ELK_TYPE_U32 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &p), ELK_ERR_INVALID);
	p.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	p.ids[0].address = 65534;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &p), ELK_OK);
}

TEST(ApiStatic64BitStartValuesAreExact)
{
	elk_point_t	p;
	uint16_t	words[4] = { 0 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "meter", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);

	/* 2^53 + 1, which a double cannot hold, and the most negative S64. */
	p = (elk_point_t){ .name = "pt4", .ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].space = ELK_MODBUS_HOLDING, .type = ELK_TYPE_U64, .value.as_u64 = 9007199254740993ull };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "meter", &p), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "meter", ELK_MODBUS_HOLDING, 0, 4, words), ELK_OK);
	ASSERT_MSG(words[0] == 0x20 && words[1] == 0 && words[2] == 0 && words[3] == 1, "%u %u %u %u",
		   words[0], words[1], words[2], words[3]);
	p = (elk_point_t){ .name = "pt5", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 4), .type = ELK_TYPE_S64,
			   .value.as_s64 = INT64_MIN + 1 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "meter", &p), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "meter", ELK_MODBUS_HOLDING, 4, 4, words), ELK_OK);
	ASSERT(words[0] == 0x8000 && words[1] == 0 && words[2] == 0 && words[3] == 1);
}

TEST(ApiEveryTypeStartsFromItsOwnValueMember)
{
	double		v = 0;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "meter", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);

	const struct
	{
		elk_point_t	point;
		double		expected;
	} cases[] = {
		{ { .type = ELK_TYPE_U16, .value.as_u16 = 65535 },	65535 },
		{ { .type = ELK_TYPE_S16, .value.as_s16 = -2 },		-2 },
		{ { .type = ELK_TYPE_U32, .value.as_u32 = 4000000000u },	4000000000.0 },
		{ { .type = ELK_TYPE_S32, .value.as_s32 = -100000 },	-100000 },
		{ { .type = ELK_TYPE_F32, .value.as_f32 = 1.5f },		1.5 },
		{ { .type = ELK_TYPE_F64, .value.as_f64 = -2.25 },	-2.25 },
	};

	for (uint32_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		elk_point_t	p = cases[i].point;

		char		name[16];

		snprintf(name, sizeof(name), "case-%u", i);
		p.name = name;
		p.ids[0].space   = ELK_MODBUS_HOLDING;
		p.ids[0].protocol = ELK_PROTOCOL_MODBUS;
		p.ids[0].address = 4 * i;
		ASSERT_EQ(elk_device_add_point(ts_ctx, "meter", &p), ELK_OK);
		ASSERT_EQ(ts_get_number(ts_ctx, "meter", ELK_MODBUS_HOLDING, 4 * i, &v), ELK_OK);
		ASSERT_MSG(v == cases[i].expected, "case %u: %f", i, v);
	}
}

TEST(ApiDevicesPointsAndValues)
{
	elk_point_t	p;
	uint16_t	words[2] = { 0, 0 };
	double		v = 0;

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "pump", .ids = { ELK_MODBUS_UNIT(7) } });
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "pump", .ids = { ELK_MODBUS_UNIT(8) } }), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "already used") != NULL);

	p = holding(0, 42);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "pump", &p), ELK_OK);
	p = (elk_point_t){ .name = "pt6", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 10), .type = ELK_TYPE_F32, .value.as_f32 = 1.5,
			      .word_order = ELK_WORDS_LOW_FIRST };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "pump", &p), ELK_OK);
	p = (elk_point_t){ .name = "pt7", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 3), .type = ELK_TYPE_BOOL, .value.as_bool = true };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "pump", &p), ELK_OK);
	p = (elk_point_t){ .name = "pt8", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_U16,
			      .kind = ELK_POINT_RAMP,
			      .ramp = { .from = 5, .to = 5, .step = 1, .every_ms = 1000, .mode = ELK_RAMP_HOLD } };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "pump", &p), ELK_OK);

	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "pump", ELK_MODBUS_HOLDING, 0, 1, words) == ELK_OK && words[0] == 42);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_INPUT, 10, &v) == ELK_OK && v == 1.5);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_COIL, 3, &v) == ELK_OK && v == 1.0);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_HOLDING, 20, &v) == ELK_OK && v == 5.0);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_HOLDING, 1, &v) != ELK_OK);	/* undefined */
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "pump", ELK_MODBUS_HOLDING, 0, 2, words) != ELK_OK);	/* 1 is undefined */

	/* A raw write behaves like a client write; the point stays writable. */
	words[0] = 99;
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "pump", ELK_MODBUS_HOLDING, 0, 1, words), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_HOLDING, 0, &v) == ELK_OK && v == 99);
	words[0] = 2;
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "pump", ELK_MODBUS_COIL, 3, 1, words) != ELK_OK);	/* bits are 0/1 */

	/* set_value claims the point for the host, also on read-only spaces. */
	ASSERT_EQ(ts_set_number(ts_ctx, "pump", ELK_MODBUS_INPUT, 10, -2.25), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_INPUT, 10, &v) == ELK_OK && v == -2.25);
	ASSERT_EQ(ts_set_number(ts_ctx, "pump", ELK_MODBUS_COIL, 3, 0), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "pump", ELK_MODBUS_COIL, 3, &v) == ELK_OK && v == 0.0);
	words[0] = 1;
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "pump", ELK_MODBUS_COIL, 3, 1, words) != ELK_OK);	/* host-owned now */
	ASSERT_EQ(ts_set_number(ts_ctx, "pump", ELK_MODBUS_HOLDING, 5, 1) != ELK_OK);	/* no point there */
}

TEST(ApiReadOnlyPointsRefuseClientsButNotTheHost)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "ro", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_point_t	p = holding(0, 5);
	uint16_t	words[1] = { 77 };
	double		v = 0;

	p.access = ELK_POINT_READ_ONLY;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "ro", &p), ELK_OK);
	p = (elk_point_t){ .name = "pt9", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0), .type = ELK_TYPE_U16, .access = ELK_POINT_READ_ONLY };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "ro", &p) != ELK_OK);

	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "ro", ELK_MODBUS_HOLDING, 0, 1, words), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "ro", ELK_MODBUS_HOLDING, 0, &v) == ELK_OK && v == 77);
	ASSERT_EQ(ts_set_number(ts_ctx, "ro", ELK_MODBUS_HOLDING, 0, 12), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "ro", ELK_MODBUS_HOLDING, 0, &v) == ELK_OK && v == 12);
}

TEST(ApiPointAccessRoundTripsAndRefusesUnknownValues)
{
	static const elk_point_access_t	ALL[] = { ELK_POINT_READ_WRITE, ELK_POINT_READ_ONLY, ELK_POINT_WRITE_ONLY, ELK_POINT_PRIVATE };
	elk_point_info_t		info;
	elk_point_t			p = holding(0, 1);

	elk_add_device(ts_ctx, &(elk_device_t){ .name = "acc", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(ELK_POINT_READ_WRITE, 0);	/* the zero value is the default */
	for (uint32_t i = 0; i < ARRAY_COUNT(ALL); i++)
	{
		p = holding(i, 1);
		p.access = ALL[i];
		ASSERT_EQ(elk_device_add_point(ts_ctx, "acc", &p), ELK_OK);
		ASSERT_EQ(elk_point_info(ts_ctx, "acc", p.name, &info), ELK_OK);
		ASSERT_EQ(info.point.access, ALL[i]);
	}
	p = holding(9, 1);
	p.access = (elk_point_access_t)4;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "acc", &p) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "access") != NULL);
	p = (elk_point_t){ .name = "bit", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 0), .type = ELK_TYPE_BOOL, .access = ELK_POINT_PRIVATE };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "acc", &p) != ELK_OK);
	p.access = ELK_POINT_WRITE_ONLY;	/* a read-only table can still refuse reads */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "acc", &p), ELK_OK);
}

TEST(ApiClockPointsShowTheWallClock)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "clock", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_point_t	p = { .name = "p", .ids[0].protocol = ELK_PROTOCOL_MODBUS, .ids[0].space = ELK_MODBUS_HOLDING, .type = ELK_TYPE_U16, .kind = ELK_POINT_CLOCK,
			      .clock.field = ELK_CLOCK_YEAR, .clock.utc = true };
	double		v = 0;

	ASSERT_EQ(elk_device_add_point(ts_ctx, "clock", &p), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "clock", ELK_MODBUS_HOLDING, 0, &v) == ELK_OK && v >= 2024);
	p.name = "p2";
	p.ids[0].address     = 1;
	p.clock.field = ELK_CLOCK_UNIX;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "clock", &p) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "32-bit") != NULL);
}

/* ---- access hook ---- */

static struct hook_log_t
{
	int		calls;
	int		reads;
	int		writes;
	elk_access_t	last;
	uint16_t	values[8];
	uint8_t		order[4];	/* kinds in call order */
	uint8_t		answer;		/* exception to return */
	double		refresh;	/* READ: set holding 0 to this */
} hook_log;

static uint8_t
test_hook(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	(void)point;
	(void)user;
	if (hook_log.calls < 4)
		hook_log.order[hook_log.calls] = (uint8_t)a->kind;
	hook_log.calls++;
	hook_log.last = *a;
	if (a->payload.table.values)
		memcpy(hook_log.values, a->payload.table.values,
		       a->payload.table.count * sizeof(uint16_t) > sizeof(hook_log.values) ?
		       sizeof(hook_log.values) : a->payload.table.count * sizeof(uint16_t));
	if (a->kind == ELK_ACCESS_READ)
	{
		hook_log.reads++;
		if (!hook_log.answer)
			ts_set_number(ctx, device, ELK_MODBUS_HOLDING, 0, hook_log.refresh);
	}
	else
		hook_log.writes++;
	return hook_log.answer;
}

static uint32_t
hook_pdu(elk_t* ctx, const char* device, const u8* req, u32 len, u8* resp)
{
	return modbus_handle_pdu(find_device_named(ctx, device), 0, req, len, resp);
}

static void
hook_device(elk_t** ctx)
{
	elk_point_t		p   = holding(0, 1);

	elk_create(ctx);
	elk_add_device(*ctx, &(elk_device_t){ .name = "hook", .ids = { ELK_MODBUS_UNIT(1) } });
	for (uint32_t i = 0; i < 4; i++)
	{
		p = holding(i, 1);
		(void)elk_device_add_point(*ctx, "hook", &p);
	}
	p = holding(10, 5);
	p.access = ELK_POINT_READ_ONLY;
	(void)elk_device_add_point(*ctx, "hook", &p);
	p = (elk_point_t){ .name = "pt10", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL };
	(void)elk_device_add_point(*ctx, "hook", &p);
	memset(&hook_log, 0, sizeof(hook_log));
	ASSERT_EQ(ts_set_access_hook(*ctx, "hook", test_hook, NULL), ELK_OK);
}

TEST(ApiAccessHookRefreshesValuesBeforeAClientRead)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 2 };

	hook_log.refresh = 321;
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp), 6);
	ASSERT_EQ(resp[2] == 0x01 && resp[3] == 0x41 && resp[5] == 1);
	ASSERT_EQ(hook_log.calls == 1 && hook_log.last.kind == ELK_ACCESS_READ);
	ASSERT_EQ(hook_log.last.payload.table.space == ELK_MODBUS_HOLDING && hook_log.last.payload.table.address == 0);
	ASSERT_EQ(hook_log.last.payload.table.count == 2 && hook_log.last.payload.table.values == NULL);
	ASSERT_EQ(hook_log.last.function_code, FC_READ_HOLDING_REGISTERS);
}

TEST(ApiAccessHookReadExceptionAnswersIt)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };

	hook_log.answer = 6;
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp), 2);
	ASSERT_EQ(resp[0] == (FC_READ_HOLDING_REGISTERS | 0x80) && resp[1] == 6);
}

TEST(ApiAccessHookWriteVetoChangesNothing)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 3, 6, 0, 7, 0, 8, 0, 9 };
	uint16_t	words[3];

	hook_log.answer = 4;
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp) == 2 && resp[1] == 4);
	ASSERT_EQ(hook_log.writes == 1 && hook_log.last.payload.table.count == 3);
	ASSERT_EQ(hook_log.values[0] == 7 && hook_log.values[1] == 8 && hook_log.values[2] == 9);
	ASSERT_EQ(elk_modbus_device_read_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 3, words), ELK_OK);
	ASSERT_EQ(words[0] == 1 && words[1] == 1 && words[2] == 1);

	hook_log.answer = 0;
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp), 5);
	ASSERT_EQ(elk_modbus_device_read_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 3, words), ELK_OK);
	ASSERT_EQ(words[0] == 7 && words[1] == 8 && words[2] == 9);
}

TEST(ApiAccessHookSeesSingleCoilAndMaskWriteResults)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		coil[] = { FC_WRITE_SINGLE_COIL, 0, 0, 0xFF, 0x00 };
	u8		mask[] = { FC_MASK_WRITE_REGISTER, 0, 1, 0x00, 0xF0, 0x00, 0x0A };
	u8		single[] = { FC_WRITE_SINGLE_REGISTER, 0, 2, 0x12, 0x34 };

	ASSERT_EQ(hook_pdu(ctx, "hook", coil, sizeof(coil), resp), 5);
	ASSERT_EQ(hook_log.last.kind == ELK_ACCESS_WRITE && hook_log.last.payload.table.space == ELK_MODBUS_COIL);
	ASSERT_EQ(hook_log.values[0] == 1 && hook_log.last.function_code == FC_WRITE_SINGLE_COIL);
	/* holding 1 is 1: (1 & 0x00F0) | (0x000A & ~0x00F0) = 0x0A */
	ASSERT_EQ(hook_pdu(ctx, "hook", mask, sizeof(mask), resp), 7);
	ASSERT_EQ(hook_log.last.payload.table.address == 1 && hook_log.last.payload.table.count == 1 && hook_log.values[0] == 0x0A);
	ASSERT_EQ(hook_log.last.function_code, FC_MASK_WRITE_REGISTER);
	ASSERT_EQ(hook_pdu(ctx, "hook", single, sizeof(single), resp), 5);
	ASSERT_EQ(hook_log.values[0] == 0x1234 && hook_log.last.function_code == FC_WRITE_SINGLE_REGISTER);
}

TEST(ApiAccessHookReadWriteMultipleWritesFirst)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_READ_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 1, 0, 1, 0, 1, 2, 0, 9 };

	hook_log.refresh = 100;
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp), 4);
	ASSERT_EQ(hook_log.calls == 2 && hook_log.order[0] == ELK_ACCESS_WRITE);
	ASSERT_EQ(hook_log.order[1], ELK_ACCESS_READ);
	ASSERT_EQ(resp[2] == 0 && resp[3] == 100);
}

TEST(ApiAccessHookIsSkippedForBadRangesAndHostCalls)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		undefined_read[] = { FC_READ_HOLDING_REGISTERS, 0x01, 0x00, 0, 1 };
	u8		undefined_write[] = { FC_WRITE_SINGLE_REGISTER, 0x01, 0x00, 0, 1 };
	u8		read_only_write[] = { FC_WRITE_SINGLE_REGISTER, 0, 10, 0, 1 };
	uint16_t	word = 5;

	ASSERT_EQ(hook_pdu(ctx, "hook", undefined_read, sizeof(undefined_read), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(hook_pdu(ctx, "hook", undefined_write, sizeof(undefined_write), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(hook_pdu(ctx, "hook", read_only_write, sizeof(read_only_write), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(elk_modbus_device_write_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 1, &word), ELK_OK);
	ASSERT_EQ(ts_set_number(ctx, "hook", ELK_MODBUS_HOLDING, 1, 3), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 1, &word), ELK_OK);
	ASSERT_EQ(hook_log.calls, 0);
}

TEST(ApiAccessHookCanBeReplacedAndCleared)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };

	ASSERT_EQ(ts_set_access_hook(ctx, "hook", test_hook, NULL), ELK_OK);	/* replace */
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp) == 4 && hook_log.calls == 1);
	ASSERT_EQ(ts_set_access_hook(ctx, "hook", NULL, NULL), ELK_OK);
	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp) == 4 && hook_log.calls == 1);
	ASSERT_EQ(ts_set_access_hook(ctx, NULL, test_hook, NULL) != ELK_OK);
}

static struct written_log_t
{
	int		calls;
	elk_access_t	seen[8];
	uint16_t	values[8][8];
	int		reentrant;	/* set holding 3 to calls on every notification */
} written_log;

static uint8_t
test_written(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	(void)point;
	int	n = written_log.calls++;

	(void)user;
	if (n < 8)
	{
		written_log.seen[n] = *a;
		if (a->payload.table.values)
			memcpy(written_log.values[n], a->payload.table.values,
			       (a->payload.table.count < 8 ? a->payload.table.count : 8) * sizeof(uint16_t));
	}
	if (written_log.reentrant)
		(void)ts_set_number(ctx, device, ELK_MODBUS_HOLDING, 3, written_log.calls);
	return 0;
}

TEST(ApiWrittenHookRunsAfterEachClientWriteFunction)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		coil[] = { FC_WRITE_SINGLE_COIL, 0, 0, 0xFF, 0x00 };
	u8		single[] = { FC_WRITE_SINGLE_REGISTER, 0, 2, 0x12, 0x34 };
	u8		multi[] = { FC_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 2, 4, 0, 7, 0, 8 };
	u8		coils[] = { FC_WRITE_MULTIPLE_COILS, 0, 0, 0, 1, 1, 0 };
	u8		mask[] = { FC_MASK_WRITE_REGISTER, 0, 1, 0x00, 0xF0, 0x00, 0x0A };
	u8		rw[] = { FC_READ_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 1, 0, 1, 0, 1, 2, 0, 9 };
	u8		read[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };
	double		v = 0;

	written_log.calls = 0;
	written_log.reentrant = 1;
	ASSERT_EQ(ts_set_hook(ctx, "hook", NULL, ELK_HOOK_AFTER_WRITE, test_written, NULL), ELK_OK);

	ASSERT_EQ(hook_pdu(ctx, "hook", coil, sizeof(coil), resp), 5);
	ASSERT_EQ(written_log.calls == 1 && written_log.seen[0].kind == ELK_ACCESS_WRITE);
	ASSERT_EQ(written_log.seen[0].payload.table.space == ELK_MODBUS_COIL && written_log.seen[0].payload.table.count == 1);
	ASSERT_EQ(written_log.values[0][0] == 1 && written_log.seen[0].function_code == FC_WRITE_SINGLE_COIL);
	ASSERT_EQ(hook_pdu(ctx, "hook", single, sizeof(single), resp), 5);
	ASSERT_EQ(written_log.calls == 2 && written_log.seen[1].payload.table.space == ELK_MODBUS_HOLDING);
	ASSERT_EQ(written_log.seen[1].payload.table.address == 2 && written_log.values[1][0] == 0x1234);
	ASSERT_EQ(hook_pdu(ctx, "hook", multi, sizeof(multi), resp), 5);
	ASSERT_EQ(written_log.calls == 3 && written_log.seen[2].payload.table.count == 2);
	ASSERT_EQ(written_log.values[2][0] == 7 && written_log.values[2][1] == 8);
	ASSERT_EQ(written_log.seen[2].function_code, FC_WRITE_MULTIPLE_REGISTERS);
	ASSERT_EQ(hook_pdu(ctx, "hook", coils, sizeof(coils), resp), 5);
	ASSERT_EQ(written_log.calls == 4 && written_log.seen[3].payload.table.space == ELK_MODBUS_COIL);
	ASSERT_EQ(written_log.values[3][0] == 0 && written_log.seen[3].function_code == FC_WRITE_MULTIPLE_COILS);
	/* holding 1 is 1: (1 & 0x00F0) | (0x000A & ~0x00F0) = 0x0A, the stored value */
	ASSERT_EQ(hook_pdu(ctx, "hook", mask, sizeof(mask), resp), 7);
	ASSERT_EQ(written_log.calls == 5 && written_log.values[4][0] == 0x0A);
	ASSERT_EQ(written_log.seen[4].function_code, FC_MASK_WRITE_REGISTER);
	ASSERT_EQ(hook_pdu(ctx, "hook", rw, sizeof(rw), resp), 4);
	ASSERT_EQ(written_log.calls == 6 && written_log.seen[5].payload.table.address == 1 && written_log.values[5][0] == 9);
	ASSERT_EQ(written_log.seen[5].function_code, FC_READ_WRITE_MULTIPLE_REGISTERS);

	/* the hook's own host writes did not recurse, and reads are not notified */
	ASSERT_EQ(hook_pdu(ctx, "hook", read, sizeof(read), resp) == 4 && written_log.calls == 6);
	ASSERT_EQ(ts_get_number(ctx, "hook", ELK_MODBUS_HOLDING, 3, &v) == ELK_OK && v == 6);
}

TEST(ApiWrittenHookRunsOncePerFileRecordSubRequest)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_WRITE_FILE_RECORD, 20,
			  6, 0, 1, 0, 0, 0, 2, 0, 5, 0, 6,	/* file 1, records 0-1 */
			  6, 0, 2, 0, 5, 0, 1, 0, 7 };		/* file 2, record 5 */
	u8		again[] = { FC_WRITE_FILE_RECORD, 9, 6, 0, 1, 0, 0, 0, 1, 0, 5 };
	uint16_t	file1[] = { 1, 2, 3 };
	uint16_t	file2[] = { 4 };
	uint16_t	out[3];

	ASSERT_EQ(elk_modbus_device_add_file_record(ctx, "hook", &(elk_modbus_file_record_t){ .file = 1, .record = 0, .count = 3, .values = file1 }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ctx, "hook", &(elk_modbus_file_record_t){ .file = 2, .record = 5, .count = 1, .values = file2 }), ELK_OK);
	written_log.calls = 0;
	written_log.reentrant = 0;
	ASSERT_EQ(ts_set_hook(ctx, "hook", NULL, ELK_HOOK_AFTER_WRITE, test_written, NULL), ELK_OK);

	ASSERT_EQ(hook_pdu(ctx, "hook", req, sizeof(req), resp), sizeof(req));
	ASSERT_EQ(written_log.calls, 2);
	ASSERT_EQ(written_log.seen[0].target == ELK_TARGET_FILE_RECORD && written_log.seen[0].payload.file_record.file == 1);
	ASSERT_EQ(written_log.seen[0].payload.table.address == 0 && written_log.seen[0].payload.table.count == 2);
	ASSERT_EQ(written_log.values[0][0] == 5 && written_log.values[0][1] == 6);
	ASSERT_EQ(written_log.seen[0].function_code, FC_WRITE_FILE_RECORD);
	ASSERT_EQ(written_log.seen[1].payload.file_record.file == 2 && written_log.seen[1].payload.file_record.record == 5 && written_log.values[1][0] == 7);
	ASSERT_EQ(elk_device_read_file_records(ctx, "hook", 1, 0, 3, out) == ELK_OK && out[0] == 5 && out[1] == 6 && out[2] == 3);

	/* a veto by the access hook happens before anything is written and never reaches it */
	memset(&hook_log, 0, sizeof(hook_log));
	hook_log.answer = 4;
	ASSERT_EQ(hook_pdu(ctx, "hook", again, sizeof(again), resp) == 2 && resp[1] == 4);
	ASSERT_EQ(written_log.calls, 2);
}

TEST(ApiWrittenHookIsSkippedForVetoesExceptionsAndHostWrites)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	hook_device(&ctx);
	u8		resp[260];
	u8		write[] = { FC_WRITE_SINGLE_REGISTER, 0, 0, 0, 5 };
	u8		undefined[] = { FC_WRITE_SINGLE_REGISTER, 0x01, 0x00, 0, 1 };
	u8		read_only[] = { FC_WRITE_SINGLE_REGISTER, 0, 10, 0, 1 };
	u8		bad_value[] = { FC_WRITE_SINGLE_COIL, 0, 0, 0x12, 0x34 };
	uint16_t	word = 5;

	written_log.calls = 0;
	written_log.reentrant = 0;
	ASSERT_EQ(ts_set_hook(ctx, "hook", NULL, ELK_HOOK_AFTER_WRITE, test_written, NULL), ELK_OK);

	hook_log.answer = 6;
	ASSERT_EQ(hook_pdu(ctx, "hook", write, sizeof(write), resp) == 2 && resp[1] == 6);
	hook_log.answer = 0;
	ASSERT_EQ(hook_pdu(ctx, "hook", undefined, sizeof(undefined), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(hook_pdu(ctx, "hook", read_only, sizeof(read_only), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(hook_pdu(ctx, "hook", bad_value, sizeof(bad_value), resp) == 2 && resp[1] == 3);
	ASSERT_EQ(elk_modbus_device_write_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 1, &word), ELK_OK);
	ASSERT_EQ(ts_set_number(ctx, "hook", ELK_MODBUS_HOLDING, 1, 3), ELK_OK);
	ASSERT_EQ(written_log.calls, 0);

	ASSERT_EQ(hook_pdu(ctx, "hook", write, sizeof(write), resp) == 5 && written_log.calls == 1);
	ASSERT_EQ(ts_set_hook(ctx, "hook", NULL, ELK_HOOK_AFTER_WRITE, NULL, NULL), ELK_OK);
	ASSERT_EQ(hook_pdu(ctx, "hook", write, sizeof(write), resp) == 5 && written_log.calls == 1);
	ASSERT_EQ(ts_set_hook(ctx, NULL, NULL, ELK_HOOK_AFTER_WRITE, test_written, NULL) != ELK_OK);
}

TEST(ApiWrittenHookRunsOncePerDeviceOnBroadcastExecute)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } });
	elk_point_t	p = holding(0, 0);
	device_t*	devices[2] = { find_device_named(ts_ctx, "a"), find_device_named(ts_ctx, "b") };
	rtu_framer_t	framer;
	rng_t		rng;
	rtu_framer_ctx_t fctx = { .devices = devices, .device_count = 2, .rng = &rng, .broadcast_execute = true };
	u8		pdu[] = { FC_WRITE_SINGLE_REGISTER, 0, 0, 0, 0x2A };
	u8		frame[MODBUS_RTU_MAX_FRAME];
	u32		len = modbus_rtu_encode(frame, 0, pdu, sizeof(pdu));

	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "b", &p), ELK_OK);
	written_log.calls = 0;
	written_log.reentrant = 0;
	ASSERT_EQ(ts_set_hook(ts_ctx, "a", NULL, ELK_HOOK_AFTER_WRITE, test_written, NULL), ELK_OK);
	ASSERT_EQ(ts_set_hook(ts_ctx, "b", NULL, ELK_HOOK_AFTER_WRITE, test_written, NULL), ELK_OK);
	rng_seed(&rng, 1);
	rtu_framer_init(&framer);
	rtu_framer_handle_frame(&framer, &fctx, 0, frame, len, NULL);
	ASSERT_EQ(written_log.calls == 2 && !framer.pending.active);
	ASSERT_EQ(written_log.values[0][0] == 0x2A && written_log.values[1][0] == 0x2A);
}

/* ---- per-point on-read/on-write callbacks ---- */

/* Tags handed to the logging callback as its user pointer, so a test can tell which point ran. */
enum point_tag_t
{
	TAG_HOLDING_0,
	TAG_HOLDING_1,
	TAG_HOLDING_2,
	TAG_COIL_0,
	TAG_DISCRETE_0,
	TAG_INPUT_0,
	TAG_DECL_READ,
	TAG_DECL_WRITE,
};

#define POINT_LOG_MAX 8

static struct point_log_t
{
	int		calls;
	int		tags[POINT_LOG_MAX];	/* tag of the callback that ran, in call order */
	elk_access_t	seen[POINT_LOG_MAX];
	uint16_t	values[POINT_LOG_MAX][8];
	double		refresh;	/* the on-read of holding 0 sets it to this */
	bool		reentrant;	/* every on-write sets holding 3 to the call count */
} point_log;

/* One logging callback serves as every on-read and on-write installed below. */
static uint8_t
log_point(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	(void)point;
	int	n = point_log.calls++;

	if (a->kind == ELK_ACCESS_READ &&
	    point_log.refresh &&
	    (int)(intptr_t)user == TAG_HOLDING_0)
		(void)ts_set_number(ctx, device, ELK_MODBUS_HOLDING, 0, point_log.refresh);
	if (a->kind == ELK_ACCESS_WRITE &&
	    point_log.reentrant)
		(void)ts_set_number(ctx, device, ELK_MODBUS_HOLDING, 3, point_log.calls);
	if (n >= POINT_LOG_MAX)
		return 0;
	point_log.tags[n] = (int)(intptr_t)user;
	point_log.seen[n] = *a;
	if (a->payload.table.values)
		memcpy(point_log.values[n], a->payload.table.values,
		       (a->payload.table.count < 8 ? a->payload.table.count : 8) * sizeof(uint16_t));
	return 0;
}

static void
install_on_read(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, int tag)
{
	ASSERT_EQ(ts_set_hook(ctx, device, ts_find_point(ctx, device, space, address), ELK_HOOK_BEFORE_READ, log_point, (void*)(intptr_t)tag), ELK_OK);
}

static void
install_on_write(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, int tag)
{
	ASSERT_EQ(ts_set_hook(ctx, device, ts_find_point(ctx, device, space, address), ELK_HOOK_AFTER_WRITE, log_point, (void*)(intptr_t)tag), ELK_OK);
}

static uint32_t
point_pdu(elk_t* ctx, const u8* req, u32 len, u8* resp)
{
	return modbus_handle_pdu(find_device_named(ctx, "hook"), 0, req, len, resp);
}

static void
point_device(elk_t** ctx)
{
	elk_point_t	p;

	elk_create(ctx);
	elk_add_device(*ctx, &(elk_device_t){ .name = "hook", .ids = { ELK_MODBUS_UNIT(1) } });
	for (uint32_t i = 0; i < 4; i++)
	{
		p = holding(i, 1);
		(void)elk_device_add_point(*ctx, "hook", &p);
	}
	p = holding(10, 5);
	p.access = ELK_POINT_READ_ONLY;
	(void)elk_device_add_point(*ctx, "hook", &p);
	p = (elk_point_t){ .name = "pt11", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL };
	(void)elk_device_add_point(*ctx, "hook", &p);
	p = (elk_point_t){ .name = "pt12", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 0), .type = ELK_TYPE_BOOL, .value.as_bool = true };
	(void)elk_device_add_point(*ctx, "hook", &p);
	p = (elk_point_t){ .name = "pt13", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0), .type = ELK_TYPE_U16, .value.as_u16 = 2 };
	(void)elk_device_add_point(*ctx, "hook", &p);
	p = (elk_point_t){ .name = "pt14", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_STRING,
			   .length = 2, .text = "hi" };
	(void)elk_device_add_point(*ctx, "hook", &p);
	memset(&point_log, 0, sizeof(point_log));
}

/* A point without a Modbus mapping has no table and address: the host reaches it by name. */
TEST(ApiUnmappedPointsAreReachedByName)
{
	elk_point_t	scratch = { .type = ELK_TYPE_F32, .value.as_f32 = 1.5, .name = "scratch" };
	elk_point_t	flag = { .type = ELK_TYPE_BOOL, .name = "flag" };
	elk_point_t	mapped = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 4), .type = ELK_TYPE_U16, .value.as_u16 = 9, .name = "mapped" };
	elk_point_t	with_hook = scratch;
	double		out = 0;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &scratch), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &flag), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &mapped), ELK_OK);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "d", "scratch", &out), ELK_OK);
	ASSERT_EQ(out, 1.5);
	ASSERT_EQ(ts_set_point_number(ts_ctx, "d", "scratch", -7.25), ELK_OK);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "d", "scratch", &out), ELK_OK);
	ASSERT_EQ(out, -7.25);
	ASSERT_EQ(ts_set_point_number(ts_ctx, "d", "flag", 3), ELK_OK);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "d", "flag", &out), ELK_OK);
	ASSERT_EQ(out, 1.0);
	ASSERT_EQ(ts_set_point_number(ts_ctx, "d", "mapped", 12), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "d", ELK_MODBUS_HOLDING, 4, &out), ELK_OK);
	ASSERT_EQ(out, 12.0);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "d", "nosuch", &out), ELK_ERR_INVALID);
	ASSERT_EQ(ts_set_point_number(ts_ctx, "d", "nosuch", 1), ELK_ERR_INVALID);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "d", NULL, &out), ELK_ERR_INVALID);

	/* A callback on a point no client can reach could never run: refused like the config does. */
	with_hook.name    = "hooked";
	with_hook.on_read = log_point;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &with_hook), ELK_ERR_INVALID);
}

TEST(ApiPointOnReadRefreshesValuesBeforeAClientRead)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	req[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 2 };

	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	point_log.refresh = 321;
	ASSERT_EQ(point_pdu(ctx, req, sizeof(req), resp), 6);
	ASSERT_EQ(resp[2] == 0x01 && resp[3] == 0x41 && resp[5] == 1);
	/* one call for the one point with a callback, for the whole request range */
	ASSERT_EQ(point_log.calls == 1 && point_log.tags[0] == TAG_HOLDING_0);
	ASSERT_EQ(point_log.seen[0].kind == ELK_ACCESS_READ);
	ASSERT_EQ(point_log.seen[0].payload.table.space == ELK_MODBUS_HOLDING && point_log.seen[0].payload.table.address == 0);
	ASSERT_EQ(point_log.seen[0].payload.table.count == 2 && point_log.seen[0].payload.table.values == NULL);
	ASSERT_EQ(point_log.seen[0].function_code, FC_READ_HOLDING_REGISTERS);
}

TEST(ApiPointOnReadRunsForEveryReadFunction)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	coils[] = { FC_READ_COILS, 0, 0, 0, 1 };
	u8	discrete[] = { FC_READ_DISCRETE_INPUTS, 0, 0, 0, 1 };
	u8	holding[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };
	u8	input[] = { FC_READ_INPUT_REGISTERS, 0, 0, 0, 1 };
	u8	rw[] = { FC_READ_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 1, 0, 2, 0, 1, 2, 0, 5 };

	install_on_read(ctx, "hook", ELK_MODBUS_COIL, 0, TAG_COIL_0);
	install_on_read(ctx, "hook", ELK_MODBUS_DISCRETE, 0, TAG_DISCRETE_0);
	install_on_read(ctx, "hook", ELK_MODBUS_INPUT, 0, TAG_INPUT_0);
	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);

	ASSERT_EQ(point_pdu(ctx, coils, sizeof(coils), resp) == 3);
	ASSERT_EQ(point_log.calls == 1 && point_log.tags[0] == TAG_COIL_0);
	ASSERT_EQ(point_log.seen[0].kind == ELK_ACCESS_READ && point_log.seen[0].payload.table.space == ELK_MODBUS_COIL);
	ASSERT_EQ(point_log.seen[0].payload.table.count == 1 && point_log.seen[0].function_code == FC_READ_COILS);

	ASSERT_EQ(point_pdu(ctx, discrete, sizeof(discrete), resp) == 3);
	ASSERT_EQ(point_log.calls == 2 && point_log.tags[1] == TAG_DISCRETE_0);
	ASSERT_EQ(point_log.seen[1].payload.table.space == ELK_MODBUS_DISCRETE && point_log.seen[1].function_code == FC_READ_DISCRETE_INPUTS);

	ASSERT_EQ(point_pdu(ctx, holding, sizeof(holding), resp) == 4);
	ASSERT_EQ(point_log.calls == 3 && point_log.tags[2] == TAG_HOLDING_0);
	ASSERT_EQ(point_log.seen[2].payload.table.space == ELK_MODBUS_HOLDING && point_log.seen[2].function_code == FC_READ_HOLDING_REGISTERS);

	ASSERT_EQ(point_pdu(ctx, input, sizeof(input), resp) == 4);
	ASSERT_EQ(point_log.calls == 4 && point_log.tags[3] == TAG_INPUT_0);
	ASSERT_EQ(point_log.seen[3].payload.table.space == ELK_MODBUS_INPUT && point_log.seen[3].function_code == FC_READ_INPUT_REGISTERS);

	/* only the read half of 17 notifies: the write half touches holding 2, without a callback */
	ASSERT_EQ(point_pdu(ctx, rw, sizeof(rw), resp) == 4);
	ASSERT_EQ(point_log.calls == 5 && point_log.tags[4] == TAG_HOLDING_0);
	ASSERT_EQ(point_log.seen[4].function_code == FC_READ_WRITE_MULTIPLE_REGISTERS);
	ASSERT_EQ(point_log.seen[4].payload.table.space == ELK_MODBUS_HOLDING && point_log.seen[4].payload.table.address == 0);
}

TEST(ApiPointOnWriteRunsAfterEachClientWriteFunction)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	coil[] = { FC_WRITE_SINGLE_COIL, 0, 0, 0xFF, 0x00 };
	u8	single[] = { FC_WRITE_SINGLE_REGISTER, 0, 2, 0x12, 0x34 };
	u8	multi[] = { FC_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 2, 4, 0, 7, 0, 8 };
	u8	coils[] = { FC_WRITE_MULTIPLE_COILS, 0, 0, 0, 1, 1, 0 };
	u8	mask[] = { FC_MASK_WRITE_REGISTER, 0, 1, 0x00, 0xF0, 0x00, 0x0A };
	u8	rw[] = { FC_READ_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 1, 0, 1, 0, 1, 2, 0, 9 };
	u8	read[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };
	double	v = 0;

	install_on_write(ctx, "hook", ELK_MODBUS_COIL, 0, TAG_COIL_0);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 1, TAG_HOLDING_1);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 2, TAG_HOLDING_2);
	point_log.reentrant = true;

	ASSERT_EQ(point_pdu(ctx, coil, sizeof(coil), resp), 5);
	ASSERT_EQ(point_log.calls == 1 && point_log.tags[0] == TAG_COIL_0);
	ASSERT_EQ(point_log.seen[0].kind == ELK_ACCESS_WRITE);
	ASSERT_EQ(point_log.seen[0].payload.table.space == ELK_MODBUS_COIL && point_log.seen[0].payload.table.address == 0);
	ASSERT_EQ(point_log.seen[0].payload.table.count == 1);
	ASSERT_EQ(point_log.values[0][0] == 1 && point_log.seen[0].function_code == FC_WRITE_SINGLE_COIL);

	ASSERT_EQ(point_pdu(ctx, single, sizeof(single), resp), 5);
	ASSERT_EQ(point_log.calls == 2 && point_log.tags[1] == TAG_HOLDING_2);
	ASSERT_EQ(point_log.seen[1].payload.table.space == ELK_MODBUS_HOLDING);
	ASSERT_EQ(point_log.seen[1].payload.table.address == 2 && point_log.values[1][0] == 0x1234);
	ASSERT_EQ(point_log.seen[1].function_code, FC_WRITE_SINGLE_REGISTER);

	/* a write spanning holding 0 and 1 notifies both points, in address order */
	ASSERT_EQ(point_pdu(ctx, multi, sizeof(multi), resp), 5);
	ASSERT_EQ(point_log.calls == 4 &&
		  point_log.tags[2] == TAG_HOLDING_0 && point_log.tags[3] == TAG_HOLDING_1);
	ASSERT_EQ(point_log.seen[2].payload.table.count == 2 && point_log.seen[2].payload.table.address == 0);
	ASSERT_EQ(point_log.values[2][0] == 7 && point_log.values[2][1] == 8);
	ASSERT_EQ(point_log.values[3][0] == 7 && point_log.values[3][1] == 8);
	ASSERT_EQ(point_log.seen[2].function_code, FC_WRITE_MULTIPLE_REGISTERS);

	ASSERT_EQ(point_pdu(ctx, coils, sizeof(coils), resp), 5);
	ASSERT_EQ(point_log.calls == 5 && point_log.tags[4] == TAG_COIL_0);
	ASSERT_EQ(point_log.seen[4].payload.table.space == ELK_MODBUS_COIL);
	ASSERT_EQ(point_log.values[4][0] == 0 && point_log.seen[4].function_code == FC_WRITE_MULTIPLE_COILS);

	/* holding 1 is 1: (1 & 0x00F0) | (0x000A & ~0x00F0) = 0x0A, the stored value */
	ASSERT_EQ(point_pdu(ctx, mask, sizeof(mask), resp), 7);
	ASSERT_EQ(point_log.calls == 6 && point_log.tags[5] == TAG_HOLDING_1);
	ASSERT_EQ(point_log.values[5][0] == 0x0A);
	ASSERT_EQ(point_log.seen[5].function_code, FC_MASK_WRITE_REGISTER);

	/* only the write half of 17 notifies */
	ASSERT_EQ(point_pdu(ctx, rw, sizeof(rw), resp), 4);
	ASSERT_EQ(point_log.calls == 7 && point_log.tags[6] == TAG_HOLDING_1);
	ASSERT_EQ(point_log.seen[6].payload.table.address == 1 && point_log.values[6][0] == 9);
	ASSERT_EQ(point_log.seen[6].function_code, FC_READ_WRITE_MULTIPLE_REGISTERS);

	/* the callback's own host write did not recurse, and reads are not notified */
	ASSERT_EQ(point_pdu(ctx, read, sizeof(read), resp) == 4 && point_log.calls == 7);
	ASSERT_EQ(ts_get_number(ctx, "hook", ELK_MODBUS_HOLDING, 3, &v) == ELK_OK && v == 7);
}

TEST(ApiPointOnWriteRunsBeforeOnReadForReadWriteMultiple)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	req[] = { FC_READ_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 1, 0, 0, 0, 1, 2, 0, 9 };

	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	point_log.refresh = 100;
	ASSERT_EQ(point_pdu(ctx, req, sizeof(req), resp), 4);
	ASSERT_EQ(point_log.calls == 2 &&
		  point_log.seen[0].kind == ELK_ACCESS_WRITE &&
		  point_log.seen[1].kind == ELK_ACCESS_READ);
	ASSERT_EQ(point_log.seen[0].payload.table.address == 0 && point_log.values[0][0] == 9);
	ASSERT_EQ(point_log.seen[1].payload.table.count == 1 && point_log.seen[1].payload.table.values == NULL);
	/* the read half served the refreshed value, not what the write half stored */
	ASSERT_EQ(resp[2] == 0 && resp[3] == 100);
}

TEST(ApiPointCallbacksRunOncePerPointInAddressOrder)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	read[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 3 };
	u8	write[] = { FC_WRITE_MULTIPLE_REGISTERS, 0, 0, 0, 3, 6, 0, 7, 0, 8, 0, 9 };
	uint16_t words[3];

	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 1, TAG_HOLDING_1);
	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 2, TAG_HOLDING_2);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 1, TAG_HOLDING_1);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 2, TAG_HOLDING_2);

	ASSERT_EQ(point_pdu(ctx, read, sizeof(read), resp), 8);
	ASSERT_EQ(point_log.calls == 3);
	for (int i = 0; i < 3; i++)
	{
		ASSERT_EQ(point_log.tags[i] == TAG_HOLDING_0 + i);
		ASSERT_EQ(point_log.seen[i].kind == ELK_ACCESS_READ);
		ASSERT_EQ(point_log.seen[i].payload.table.address == 0 && point_log.seen[i].payload.table.count == 3);
		ASSERT_EQ(point_log.seen[i].payload.table.values == NULL);
	}

	point_log.calls = 0;
	ASSERT_EQ(point_pdu(ctx, write, sizeof(write), resp), 5);
	ASSERT_EQ(point_log.calls == 3);
	for (int i = 0; i < 3; i++)
	{
		ASSERT_EQ(point_log.tags[i] == TAG_HOLDING_0 + i);
		ASSERT_EQ(point_log.seen[i].kind == ELK_ACCESS_WRITE);
		ASSERT_EQ(point_log.seen[i].payload.table.address == 0 && point_log.seen[i].payload.table.count == 3);
		ASSERT_EQ(point_log.values[i][0] == 7 &&
			  point_log.values[i][1] == 8 &&
			  point_log.values[i][2] == 9);
	}
	ASSERT_EQ(elk_modbus_device_read_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 3, words), ELK_OK);
	ASSERT_EQ(words[0] == 7 && words[1] == 8 && words[2] == 9);
}

TEST(ApiPointCallbacksAreSkippedForHostCallsAndExceptions)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	undefined_read[] = { FC_READ_HOLDING_REGISTERS, 0x01, 0x00, 0, 1 };
	u8	undefined_write[] = { FC_WRITE_SINGLE_REGISTER, 0x01, 0x00, 0, 1 };
	u8	read_only_write[] = { FC_WRITE_SINGLE_REGISTER, 0, 10, 0, 1 };
	u8	bad_value[] = { FC_WRITE_SINGLE_COIL, 0, 0, 0x12, 0x34 };
	char	text[8];
	uint16_t word = 5;

	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);

	/* requests answered with an exception never reach the callbacks */
	ASSERT_EQ(point_pdu(ctx, undefined_read, sizeof(undefined_read), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(point_pdu(ctx, undefined_write, sizeof(undefined_write), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(point_pdu(ctx, read_only_write, sizeof(read_only_write), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(point_pdu(ctx, bad_value, sizeof(bad_value), resp) == 2 && resp[1] == 3);

	/* host reads and writes see the stored value, with no callback */
	ASSERT_EQ(elk_modbus_device_write_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 1, &word), ELK_OK);
	ASSERT_EQ(ts_set_number(ctx, "hook", ELK_MODBUS_HOLDING, 1, 3), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ctx, "hook", ELK_MODBUS_HOLDING, 0, 1, &word), ELK_OK);
	ASSERT_EQ(ts_get_text(ctx, "hook", ELK_MODBUS_HOLDING, 20, text, sizeof(text)), ELK_OK);
	ASSERT_EQ(point_log.calls, 0);
}

TEST(ApiPointCallbacksCanBeReplacedAndCleared)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	u8	resp[260];
	u8	read[] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };
	u8	write[] = { FC_WRITE_SINGLE_REGISTER, 0, 0, 0, 5 };

	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	ASSERT_EQ(point_pdu(ctx, read, sizeof(read), resp) == 4 && point_log.calls == 1);
	install_on_read(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_1);	/* replaces */
	ASSERT_EQ(point_pdu(ctx, read, sizeof(read), resp) == 4 && point_log.calls == 2);
	ASSERT_EQ(point_log.tags[1] == TAG_HOLDING_1);
	ASSERT_EQ(ts_set_hook(ctx, "hook", ts_find_point(ctx, "hook", ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, NULL, NULL), ELK_OK);
	ASSERT_EQ(point_pdu(ctx, read, sizeof(read), resp) == 4 && point_log.calls == 2);

	install_on_write(ctx, "hook", ELK_MODBUS_HOLDING, 0, TAG_HOLDING_0);
	ASSERT_EQ(point_pdu(ctx, write, sizeof(write), resp) == 5 && point_log.calls == 3);
	ASSERT_EQ(ts_set_hook(ctx, "hook", ts_find_point(ctx, "hook", ELK_MODBUS_HOLDING, 0), ELK_HOOK_AFTER_WRITE, NULL, NULL), ELK_OK);
	ASSERT_EQ(point_pdu(ctx, write, sizeof(write), resp) == 5 && point_log.calls == 3);

	/* no point starts at the address, and the device and table are checked */
	ASSERT_EQ(ts_set_hook(ctx, "hook", "no-such-point", ELK_HOOK_BEFORE_READ, log_point, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(ts_set_hook(ctx, "hook", "no-such-point", ELK_HOOK_AFTER_WRITE, log_point, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(ts_set_hook(ctx, NULL, ts_find_point(ctx, NULL, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, log_point, NULL) != ELK_OK);
	ASSERT_EQ(ts_set_hook(ctx, "hook", ts_find_point(ctx, "hook", (elk_modbus_space_t)9, 0), ELK_HOOK_BEFORE_READ, log_point, NULL), ELK_OK);	/* no point: the whole device */
	ASSERT_EQ(ts_set_hook(ctx, "hook", NULL, ELK_HOOK_BEFORE_READ, NULL, NULL), ELK_OK);
	ASSERT_EQ(ts_set_hook(ctx, "hook", ts_find_point(ctx, "hook", ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_WRITE, log_point, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(ts_set_hook(ctx, "hook", NULL, ELK_HOOK_PHASE_COUNT, log_point, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_hook(ctx, NULL), ELK_ERR_INVALID);
}

TEST(ApiPointAtReturnsTheCallbacksAsSet)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	point_device(&ctx);
	elk_device_info_t info;
	elk_point_t	p = holding(30, 1);
	elk_point_t	q = holding(31, 1);
	elk_point_t	out;
	u32		index = 0;
	u8		resp[260];
	u8		read[] = { FC_READ_HOLDING_REGISTERS, 0, 30, 0, 1 };
	u8		write[] = { FC_WRITE_SINGLE_REGISTER, 0, 30, 0, 5 };

	p.on_read       = log_point;
	p.on_read_user  = (void*)(intptr_t)TAG_DECL_READ;
	p.on_write      = log_point;
	p.on_write_user = (void*)(intptr_t)TAG_DECL_WRITE;
	ASSERT_EQ(elk_device_add_point(ctx, "hook", &p), ELK_OK);
	ASSERT_EQ(elk_device_info(ctx, "hook", &info), ELK_OK);
	for (int s = 0; s < ELK_MODBUS_SPACE_COUNT; s++)
		index += info.point_count[s];
	ASSERT_EQ(ts_point_at(ctx, "hook", index - 1, &out));
	ASSERT_EQ(out.on_read == p.on_read && out.on_read_user == p.on_read_user);
	ASSERT_EQ(out.on_write == p.on_write && out.on_write_user == p.on_write_user);

	/* declarative callbacks fire like the ones installed with the setters */
	ASSERT_EQ(point_pdu(ctx, read, sizeof(read), resp) == 4 && point_log.calls == 1);
	ASSERT_EQ(point_log.tags[0] == TAG_DECL_READ);
	ASSERT_EQ(point_pdu(ctx, write, sizeof(write), resp) == 5 && point_log.calls == 2);
	ASSERT_EQ(point_log.tags[1] == TAG_DECL_WRITE);

	/* a point configured through the setters reports the same callbacks */
	ASSERT_EQ(elk_device_add_point(ctx, "hook", &q), ELK_OK);
	ASSERT_EQ(ts_set_hook(ctx, "hook", ts_find_point(ctx, "hook", ELK_MODBUS_HOLDING, 31), ELK_HOOK_BEFORE_READ, p.on_read, p.on_read_user), ELK_OK);
	ASSERT_EQ(ts_set_hook(ctx, "hook", ts_find_point(ctx, "hook", ELK_MODBUS_HOLDING, 31), ELK_HOOK_AFTER_WRITE, p.on_write, p.on_write_user), ELK_OK);
	ASSERT_EQ(ts_point_at(ctx, "hook", index, &out));
	ASSERT_EQ(out.on_read == p.on_read && out.on_read_user == p.on_read_user);
	ASSERT_EQ(out.on_write == p.on_write && out.on_write_user == p.on_write_user);
}

TEST(ApiPointOnWriteRunsOncePerPointPerDeviceOnBroadcastExecute)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } });
	elk_point_t	p = holding(0, 0);
	device_t*	devices[2] = { find_device_named(ts_ctx, "a"), find_device_named(ts_ctx, "b") };
	rtu_framer_t	framer;
	rng_t		rng;
	rtu_framer_ctx_t fctx = { .devices = devices, .device_count = 2, .rng = &rng, .broadcast_execute = true };
	u8	pdu[] = { FC_WRITE_SINGLE_REGISTER, 0, 0, 0, 0x2A };
	u8	frame[MODBUS_RTU_MAX_FRAME];
	u32	len = modbus_rtu_encode(frame, 0, pdu, sizeof(pdu));

	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "b", &p), ELK_OK);
	memset(&point_log, 0, sizeof(point_log));
	ASSERT_EQ(ts_set_hook(ts_ctx, "a", ts_find_point(ts_ctx, "a", ELK_MODBUS_HOLDING, 0), ELK_HOOK_AFTER_WRITE, log_point, (void*)(intptr_t)TAG_HOLDING_0), ELK_OK);
	ASSERT_EQ(ts_set_hook(ts_ctx, "b", ts_find_point(ts_ctx, "b", ELK_MODBUS_HOLDING, 0), ELK_HOOK_AFTER_WRITE, log_point, (void*)(intptr_t)TAG_HOLDING_0), ELK_OK);
	rng_seed(&rng, 1);
	rtu_framer_init(&framer);
	rtu_framer_handle_frame(&framer, &fctx, 0, frame, len, NULL);
	ASSERT_EQ(point_log.calls == 2 && !framer.pending.active);
	ASSERT_EQ(point_log.values[0][0] == 0x2A && point_log.values[1][0] == 0x2A);
	ASSERT_EQ(point_log.tags[0] == TAG_HOLDING_0 && point_log.tags[1] == TAG_HOLDING_0);
}

TEST(ApiLastErrorKeepsTheMostRecentFailure)
{
	elk_point_t	p = holding(0, 1);

	ASSERT_EQ(ts_ctx != NULL);
	ASSERT_EQ(elk_last_error(ts_ctx)[0], '\0');
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "a", ""), ELK_ERR_INVALID);
	ASSERT_EQ(elk_last_error(ts_ctx)[0] != '\0');
	/* A call that returns the code reports it itself, and its text replaces the previous one. */
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, "/nonexistent/elk.scm", NULL) != ELK_OK);
	ASSERT_EQ(elk_last_error(ts_ctx)[0] != '\0');
	/* Success leaves the last error alone. */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p), ELK_OK);
	ASSERT_EQ(elk_last_error(ts_ctx)[0] != '\0');
	p.name = "again";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p) == ELK_ERR_INVALID && strstr(elk_last_error(ts_ctx), "already used"));
	ASSERT_EQ(elk_modbus_probe(NULL, 1, 100) == ELK_ERR_INVALID && elk_last_error(NULL)[0] != '\0');
}

TEST(ApiRejectsBadInput)
{
	elk_point_t	p;
	char		name[100];

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } });

	/* The same unit id is accepted (another endpoint may use it) but one endpoint cannot serve both. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "again", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "again", "ep") == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "unit id 1") != NULL);
	memset(name, 'x', sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = name, .ids = { ELK_MODBUS_UNIT(2) } }) != ELK_OK && strstr(elk_last_error(ts_ctx), "must be 1 to 63"));
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "Pump station", .ids = { ELK_MODBUS_UNIT(2) } }) != ELK_OK &&
		  strstr(elk_last_error(ts_ctx), "lowercase letters, digits or '-'") != NULL);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "ok", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, NULL) != ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "twice", .ids = { ELK_MODBUS_UNIT(3), ELK_MODBUS_UNIT(4) } }) != ELK_OK &&
		  strstr(elk_last_error(ts_ctx), "same protocol") != NULL);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "unknown", .ids = { { .protocol = ELK_PROTOCOL_COUNT } } }) != ELK_OK &&
		  strstr(elk_last_error(ts_ctx), "unknown protocol") != NULL);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "big", .ids = { ELK_MODBUS_UNIT(257) } }) != ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "bad", .ids = { ELK_MODBUS_UNIT(3), ELK_MQTT("a/+") } }) != ELK_OK &&
		  strstr(elk_last_error(ts_ctx), "prefix") != NULL);

	p = holding(0, 1);
	p.type = ELK_TYPE_BOOL;					/* bool in a register table */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK && elk_last_error(ts_ctx)[0]);
	p = holding(65535, 1);
	p.type = ELK_TYPE_U32;					/* does not fit */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);
	p = holding(5, 1);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	p.name = "again";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK && strstr(elk_last_error(ts_ctx), "already used"));
	p = holding(6, 0);
	p.kind = ELK_POINT_RAMP;					/* step 0 */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);
	p = (elk_point_t){ .name = "pt15", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 1), .type = ELK_TYPE_BOOL,
			      .kind = ELK_POINT_RAMP, .ramp = { .step = 1, .every_ms = 1 } };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);	/* ramping coil */
	p = holding(7, 0);
	p.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	p.ids[0].space = (elk_modbus_space_t)9;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);

	for (int unit = 3; unit < ELK_MAX_DEVICES; unit++)
	{
		snprintf(name, sizeof(name), "unit-%d", unit);
		ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = name, .ids = { ELK_MODBUS_UNIT((uint8_t)unit) } }), ELK_OK);
	}
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "one-too-many", .ids = { ELK_MODBUS_UNIT(100) } }) != ELK_OK);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "too many devices") != NULL);
}

TEST(ApiServesDevicesOverTcpAndRejectsBadServers)
{
	elk_point_t	p = holding(0, 0x1234);
	elk_endpoint_t o = { 0 };
	const char* endpoint;
	const char* other;
	u8		resp[MODBUS_MAX_PDU];
	u32		len = 0;
	int		fd;

	ASSERT_EQ(ts_ctx != NULL);
	o.name = "ep";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) != ELK_OK);	/* no devices yet */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "no devices") != NULL);

	elk_add_device(ts_ctx, &(elk_device_t){ .name = "tcp", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "tcp", &p) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "tcp", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "tcp", "busy"), ELK_OK);
	ts_endpoint_create(ts_ctx, &o, &endpoint);
	ASSERT_EQ(endpoint != NULL);
	ASSERT_EQ(elk_endpoint_pty_name(ts_ctx, endpoint), NULL);
	o.name = "busy";		/* a fresh id: the tcp port itself is in use */
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) != ELK_OK && elk_last_error(ts_ctx)[0]);	/* port in use */

	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd));
	ASSERT_EQ(ts_mbap_recv(fd, 1, 7, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[2] == 0x12 && resp[3] == 0x34);

	/* A host change shows up on the wire. */
	ASSERT_EQ(ts_set_number(ts_ctx, "tcp", ELK_MODBUS_HOLDING, 0, 0x4321), ELK_OK);
	ASSERT_EQ(ts_mbap_send(fd, 1, 8, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd));
	ASSERT_EQ(ts_mbap_recv(fd, 1, 8, resp, &len, 1000));
	ASSERT_EQ(resp[2] == 0x43 && resp[3] == 0x21);

	ASSERT_EQ(elk_stop_endpoint(ts_ctx, "nope"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_stop_endpoint(ts_ctx, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_stop_endpoint(ts_ctx, endpoint), ELK_OK);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	elk_remove_endpoint(ts_ctx, endpoint);
	elk_remove_endpoint(NULL, NULL);

	/* The slot and the port are free again. */
	o.name = "ep";
	ts_endpoint_create(ts_ctx, &o, &other);
	ASSERT_EQ(other != NULL);
	o.name = "busy";		/* keep the running endpoint's id out of the way */
	o.link.kind = ELK_LINK_SERIAL; o.framing = ELK_FRAMING_MODBUS_RTU;
	o.link.serial.path = NULL;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) != ELK_OK && strstr(elk_last_error(ts_ctx), "path"));
	o.link.kind = ELK_LINK_FD; o.framing = ELK_FRAMING_MODBUS_ASCII;
	o.link.fd.fd = -1;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) != ELK_OK && strstr(elk_last_error(ts_ctx), "fd"));
	o.link.fd.fd = 0;
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.tcp.tls.enabled = true;	/* unreadable files, or a build without TLS */
	o.link.tcp.tls.certificate = "/nonexistent/cert.pem";
	o.link.tcp.tls.private_key = "/nonexistent/key.pem";
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) != ELK_OK && elk_last_error(ts_ctx)[0]);
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.tcp.address = "01234567890123456789012345678901234567890123456789012345678901234567890123456789"
			 "01234567890123456789012345678901234567890123456789";
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) != ELK_OK && strstr(elk_last_error(ts_ctx), "too long"));
}

/* Runs elk_modbus_probe() == ELK_OK on a thread (it blocks) while this thread steps the endpoint. */
typedef struct probe_job probe_job_t;
struct probe_job
{
	const elk_endpoint_t*	o;
	uint8_t				unit;
	_Atomic int			done;
	bool				ok;
};

static void*
probe_thread(void* arg)
{
	probe_job_t* job = arg;

	job->ok = elk_modbus_probe(job->o, job->unit, 2000) == ELK_OK;
	atomic_store(&job->done, 1);
	return NULL;
}

static bool
probe_child(elk_t* ctx, const char* endpoint, const elk_endpoint_t* o, uint8_t unit)
{
	probe_job_t job = { .o = o, .unit = unit };
	pthread_t thread;

	if (pthread_create(&thread, NULL, probe_thread, &job) != 0)
		return false;
	while (!atomic_load(&job.done))
	{
		if (endpoint)
			(void)elk_step(ctx, 1);
		else
			usleep(1000);
	}
	pthread_join(thread, NULL);
	return job.ok;
}

TEST(ApiProbeAnswersOnEveryNetworkMode)
{
	static const transport_t modes[] = {
		XPORT_TCP, XPORT_UDP, XPORT_RTU_TCP, XPORT_RTU_UDP,
		XPORT_ASCII_TCP, XPORT_ASCII_UDP,
	};

	for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
	{
		elk_t*	ctx = NULL;
		elk_create(&ctx);
		DEFER(ts_defer_destroy, &ctx);
		elk_endpoint_t o = { 0 };
		const char* endpoint;

		ASSERT_EQ(ctx != NULL && elk_add_device(ctx, &(elk_device_t){ .name = "probe", .ids = { ELK_MODBUS_UNIT(9) } }) == ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ctx, "probe", "ep"), ELK_OK);
		o.name = "ep";
		ts_endpoint_transport(&o, modes[i]);
		o.link.tcp.port = ts_free_port();
		ts_endpoint_create(ctx, &o, &endpoint);
		ASSERT_EQ(endpoint != NULL);
		ASSERT_EQ(probe_child(ctx, endpoint, &o, 9));
		o.link.tcp.address = "0.0.0.0";	/* a wildcard bind is probed through loopback */
		ASSERT_EQ(probe_child(ctx, endpoint, &o, 9));
	}
}

TEST(ApiProbeFailsWithoutAServer)
{
	elk_endpoint_t o = { 0 };

	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(elk_modbus_probe(&o, 1, 500) != ELK_OK && strstr(elk_last_error(NULL), "connect") != NULL);
	o.link.kind = ELK_LINK_UDP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	ASSERT_EQ(elk_modbus_probe(&o, 1, 500) != ELK_OK && elk_last_error(NULL)[0]);
	o.link.kind = ELK_LINK_PTY; o.framing = ELK_FRAMING_MODBUS_RTU;
	ASSERT_EQ(elk_modbus_probe(&o, 1, 500) != ELK_OK && strstr(elk_last_error(NULL), "tcp or udp link") != NULL);
	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	ASSERT_EQ(elk_modbus_probe(&o, 0, 500) != ELK_OK && strstr(elk_last_error(NULL), "broadcast") != NULL);
	ASSERT_EQ(elk_modbus_probe(NULL, 1, 500) != ELK_OK);
}

TEST(ApiProbeFailsWhenTheUnitIsUnknownOrSilent)
{
	elk_endpoint_t o = { 0 };
	const char* endpoint;

	ASSERT_EQ(ts_ctx != NULL && elk_add_device(ts_ctx, &(elk_device_t){ .name = "probe", .ids = { ELK_MODBUS_UNIT(9) } }) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "probe", "ep"), ELK_OK);
	o.name = "ep";
	o.link.kind = ELK_LINK_TCP; o.framing = ELK_FRAMING_MODBUS_RTU;	/* an unknown RTU unit gets no reply */
	o.link.tcp.port = ts_free_port();
	ts_endpoint_create(ts_ctx, &o, &endpoint);
	ASSERT_EQ(endpoint != NULL);
	ASSERT_EQ(!probe_child(ts_ctx, endpoint, &o, 10));
	ASSERT_EQ(probe_child(ts_ctx, endpoint, &o, 9));
}

/* Steps the endpoint until `fd` has a full HTTP response (the endpoint closes after it). */
static bool
http_get(elk_t* ctx, u16 port, const char* path, char* out, u32 cap)
{
	char	req[128];
	int	fd = ts_connect_loopback(port, AF_INET, 1000);
	u32	len = 0;
	u64	deadline = os_now_ms() + 2000;

	if (fd < 0)
		return false;
	snprintf(req, sizeof(req), "GET %s HTTP/1.1\r\nHost: test\r\n\r\n", path);
	if (send(fd, req, strlen(req), MSG_NOSIGNAL) != (ssize_t)strlen(req))
	{
		close(fd);
		return false;
	}
	while (os_now_ms() < deadline && len + 1 < cap)
	{
		struct pollfd	pfd = { .fd = fd, .events = POLLIN };
		ssize_t		got;

		(void)elk_step(ctx, 5);
		if (poll(&pfd, 1, 0) <= 0)
			continue;
		got = recv(fd, out + len, cap - 1 - len, 0);
		if (got <= 0)
			break;
		len += (u32)got;
	}
	out[len] = '\0';
	close(fd);
	return len > 0;
}

TEST(ApiServesHealthAndMetricsOverHttp)
{
	elk_point_t	p = holding(0, 0x1234);
	elk_endpoint_t o = { 0 };
	elk_endpoint_t clash;
	const char* endpoint;
	static char	text[40000];
	u8		resp[MODBUS_MAX_PDU];
	u32		len = 0;
	int		fd;

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "http", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "http", &p) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "http", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "http", "http"), ELK_OK);
	ASSERT_EQ(o.http_address == NULL && o.http_port == 0);
	ASSERT_EQ(!o.http_ui && o.http_allowed_hosts == NULL);
	o.name                = "ep";
	o.link.tcp.port              = ts_free_port();
	o.http_address = "127.0.0.1";
	o.http_port         = ts_free_port();
	ts_endpoint_create(ts_ctx, &o, &endpoint);
	ASSERT_EQ(endpoint != NULL);

	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0 && ts_mbap_send(fd, 1, 9, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd) && ts_mbap_recv(fd, 1, 9, resp, &len, 1000));

	ASSERT_EQ(http_get(ts_ctx, o.http_port, "/healthz", text, sizeof(text)));
	ASSERT_EQ(strncmp(text, "HTTP/1.1 200 OK", 15) == 0);
	ASSERT_EQ(http_get(ts_ctx, o.http_port, "/readyz", text, sizeof(text)));
	ASSERT_EQ(strncmp(text, "HTTP/1.1 200 OK", 15) == 0);
	ASSERT_EQ(http_get(ts_ctx, o.http_port, "/metrics", text, sizeof(text)));
	ASSERT_EQ(strstr(text, "\nelk_requests_total{fc=\"3\"} 1\n") != NULL);
	ASSERT_EQ(strstr(text, "\nelk_device_responses_total{unit=\"1\",result=\"ok\"} 1\n") != NULL);
	ASSERT_EQ(strstr(text, "\nelk_connections_total 1\n") != NULL);

	size_t	length = 0;

	ASSERT_EQ(elk_endpoint_metrics(ts_ctx, endpoint, text, sizeof(text), &length), ELK_OK);
	len = (u32)length;
	ASSERT_EQ(len, strlen(text));
	ASSERT_EQ(strstr(text, "\nelk_ready 1\n") != NULL);
	ASSERT_EQ(elk_endpoint_metrics(ts_ctx, endpoint, text, 16, NULL), ELK_ERR_NOMEM);

	/* The endpoint port is taken now: a second endpoint fails like a busy listener. */
	clash                   = o;
	clash.name                = "http";	/* a fresh id: the HTTP port itself is in use */
	clash.link.tcp.port              = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &clash, &(const char*){ NULL }), ELK_ERR_LISTEN);
	clash.http_address = "bad host!";
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &clash, &(const char*){ NULL }) == ELK_ERR_INVALID && strstr(elk_last_error(ts_ctx), "HTTP address") != NULL);
	clash.http_address = "127.0.0.1";
	clash.http_allowed_hosts = "a b";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &clash) != ELK_OK && strstr(elk_last_error(ts_ctx), "allowed hosts") != NULL);
	clash.http_allowed_hosts = "sim.lab,elk";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &clash), ELK_OK);

	(void)elk_stop_endpoint(ts_ctx, endpoint);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	elk_remove_endpoint(ts_ctx, endpoint);
}

TEST(ApiBindsHostNames)
{
	static const char UNRESOLVABLE[] = "elk-no-such-host.invalid";
	elk_point_t	p = holding(0, 0x1234);
	elk_endpoint_t o = { 0 };
	const char* endpoint;
	static char	text[40000];
	u8		resp[MODBUS_MAX_PDU];
	u32		len = 0;
	int		fd;

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "names", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "names", &p) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "names", "ep"), ELK_OK);

	/* A name resolves at creation; IPv4 is tried first, so "localhost" is 127.0.0.1. */
	o.name           = "ep";
	o.link.tcp.address      = "localhost";
	o.link.tcp.port              = ts_free_port();
	o.http_address = "localhost";
	o.http_port         = ts_free_port();
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint) == ELK_OK && endpoint != NULL);
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0 && ts_mbap_send(fd, 1, 9, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd) && ts_mbap_recv(fd, 1, 9, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[2] == 0x12 && resp[3] == 0x34);
	ASSERT_EQ(http_get(ts_ctx, o.http_port, "/healthz", text, sizeof(text)));
	ASSERT_EQ(strncmp(text, "HTTP/1.1 200 OK", 15) == 0);
	elk_remove_endpoint(ts_ctx, endpoint);
	ts_defer_close_fd(&fd);

	/* The same for a datagram transport. */
	o.link.kind = ELK_LINK_UDP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	o.http_address = NULL;
	o.link.udp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint) == ELK_OK && endpoint != NULL);
	fd = ts_udp_loopback(o.link.udp.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0 && ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd) && ts_udp_mbap_recv(fd, 1, 7, resp, &len, 1000));
	elk_remove_endpoint(ts_ctx, endpoint);

	/* A name that does not resolve fails with its own message, in check and in create. */
	o = (elk_endpoint_t){ 0 };
	o.name = "ep";
	o.link.udp.address = UNRESOLVABLE;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "does not resolve") != NULL);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), UNRESOLVABLE) != NULL);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint) == ELK_ERR_INVALID && endpoint == NULL);
	o = (elk_endpoint_t){ 0 };
	o.name = "ep";
	o.http_address = UNRESOLVABLE;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "HTTP address") != NULL);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "does not resolve") != NULL);
	o.http_address = "bad host!";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_ERR_INVALID);
}

TEST(ApiServesDevicesOverDatagramModes)
{
	static const transport_t modes[] = { XPORT_UDP, XPORT_ASCII_UDP, XPORT_RTU_UDP };

	for (u32 c = 0; c < sizeof(modes) / sizeof(modes[0]); c++)
	{
		elk_t*	ctx = NULL;
		elk_create(&ctx);
		DEFER(ts_defer_destroy, &ctx);
		elk_point_t	p = holding(0, 0x1234);
		elk_endpoint_t o = { 0 };
		const char* endpoint;
		u8		raw[MODBUS_ASCII_MAX_FRAME];
		u8		decoded[MODBUS_MAX_PDU + 2];
		u8		addr = 1;
		const u8*	pdu = NULL;
		u32		pdu_len = 0;
		s32		got;
		int		fd;

		ASSERT_EQ(ctx != NULL);
		elk_add_device(ctx, &(elk_device_t){ .name = "datagram", .ids = { ELK_MODBUS_UNIT(1) } });
		ASSERT_EQ(elk_device_add_point(ctx, "datagram", &p) == ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ctx, "datagram", "ep"), ELK_OK);
		o.name = "ep";
		ts_endpoint_transport(&o, modes[c]);
		o.link.tcp.port = ts_free_port();
		ts_endpoint_create(ctx, &o, &endpoint);
		ASSERT_EQ(endpoint != NULL);

		fd = ts_udp_loopback(o.link.tcp.port, AF_INET, 1000);
		DEFER(ts_defer_close_fd, &fd);
		ASSERT_EQ(fd >= 0);
		if (modes[c] == XPORT_UDP)
		{
			ASSERT_EQ(ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
			ASSERT_EQ(pump(ctx, fd));
			ASSERT_EQ(ts_udp_mbap_recv(fd, 1, 7, decoded, &pdu_len, 1000));
			pdu = decoded;
		}
		else
		{
			got = (s32)(modes[c] == XPORT_ASCII_UDP
				    ? modbus_ascii_encode(raw, 1, READ_HOLDING, sizeof(READ_HOLDING))
				    : modbus_rtu_encode(raw, 1, READ_HOLDING, sizeof(READ_HOLDING)));
			ASSERT_EQ(got > 0 && send(fd, raw, (size_t)got, 0) == got);
			ASSERT_EQ(pump(ctx, fd));
			got = ts_udp_recv(fd, raw, sizeof(raw), 1000);
			ASSERT_EQ(got > 0);
			if (modes[c] == XPORT_ASCII_UDP)
				ASSERT_EQ(modbus_ascii_decode(raw, (u32)got, decoded, &addr, &pdu, &pdu_len));
			else
				ASSERT_EQ(modbus_rtu_decode(raw, (u32)got, &addr, &pdu, &pdu_len));
		}
		ASSERT_EQ(addr == 1 && pdu_len == 4 && pdu[2] == 0x12 && pdu[3] == 0x34);

		(void)elk_stop_endpoint(ctx, endpoint);
		ASSERT_EQ(elk_step(ctx, 0), ELK_STOPPED);
		elk_remove_endpoint(ctx, endpoint);

		o.framing = (elk_framing_t)(ELK_FRAMING_MQTT + 1);
		ASSERT_EQ(ts_endpoint_create(ctx, &o, &(const char*){ NULL }) != ELK_OK && elk_last_error(ctx)[0]);
		o.link.kind = (elk_link_t)99;
		ASSERT_EQ(ts_endpoint_create(ctx, &o, &(const char*){ NULL }) != ELK_OK && elk_last_error(ctx)[0]);
	}
}

TEST(ApiListsRunningServersWithTheirOptions)
{
	elk_point_t		p = holding(0, 1);
	elk_endpoint_t	o = { 0 };
	elk_endpoint_t	got;
	const char*	a = NULL;
	const char*	b = NULL;

	elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "a"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "b"), ELK_OK);
	ASSERT_EQ(ts_endpoint_at(ts_ctx, 0), NULL);
	o.name   = "a";
	o.link.tcp.port = ts_free_port();
	ASSERT_MSG(ts_endpoint_create(ts_ctx, &o, &a) == ELK_OK, "%s", elk_last_error(ts_ctx));
	o.name   = "b";
	o.link.kind = ELK_LINK_UDP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	o.link.udp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &b), ELK_OK);

	ASSERT_EQ(ts_endpoint_at(ts_ctx, 0), a);
	ASSERT_EQ(ts_endpoint_at(ts_ctx, 1), b);
	ASSERT_EQ(ts_endpoint_at(ts_ctx, 2), NULL);
	ASSERT_EQ(elk_get_endpoint_options(ts_ctx, b, &got), ELK_OK);
	ASSERT_EQ(strcmp(got.name, "b"), 0);
	ASSERT_EQ(got.link.kind, ELK_LINK_UDP);
	ASSERT_EQ(got.link.udp.port, o.link.udp.port);
	ASSERT_EQ(elk_get_endpoint_options(NULL, NULL, &got), ELK_ERR_INVALID);

	elk_remove_endpoint(ts_ctx, a);
	ASSERT_EQ(ts_endpoint_at(ts_ctx, 0), b);
	ASSERT_EQ(ts_endpoint_at(ts_ctx, 1), NULL);
}

TEST(ApiPortZeroReportsThePortTheOsPicked)
{
	static const transport_t	modes[] = {
		XPORT_TCP, XPORT_RTU_TCP, XPORT_ASCII_TCP,
		XPORT_UDP, XPORT_RTU_UDP, XPORT_ASCII_UDP,
	};
	elk_point_t	p   = holding(0, 0x1234);

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "ep"), ELK_OK);
	for (u32 i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
	{
		elk_endpoint_t	o = { 0 };
		elk_endpoint_t	got;
		const char*		endpoint = NULL;
		bool			udp = modes[i] == XPORT_UDP || modes[i] == XPORT_RTU_UDP ||
					      modes[i] == XPORT_ASCII_UDP;
		int			fd;

		ts_endpoint_transport(&o, modes[i]);
		o.name                = "ep";
		o.link.tcp.any_port              = true;
		o.http_address = "127.0.0.1";
		o.http_any_port         = true;
		ASSERT_MSG(ts_endpoint_create(ts_ctx, &o, &endpoint) == ELK_OK, "%s: %s",
			   transport_name(modes[i]), elk_last_error(ts_ctx));
		ASSERT_EQ(elk_get_endpoint_options(ts_ctx, endpoint, &got), ELK_OK);
		ASSERT_MSG(got.link.tcp.port != 0, "%s", transport_name(modes[i]));
		ASSERT_MSG(got.http_port != 0 && got.http_port != got.link.tcp.port, "%s", transport_name(modes[i]));
		fd = udp ? ts_udp_loopback(got.link.tcp.port, AF_INET, 1000) : ts_connect_loopback(got.link.tcp.port, AF_INET, 1000);
		DEFER(ts_defer_close_fd, &fd);
		ASSERT_MSG(fd >= 0, "%s", transport_name(modes[i]));
		if (modes[i] == XPORT_TCP ||
		    modes[i] == XPORT_UDP)
		{
			u8	resp[MODBUS_MAX_PDU];
			u32	len = 0;

			ASSERT(ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
			ASSERT(pump(ts_ctx, fd));
			ASSERT(udp ? ts_udp_mbap_recv(fd, 1, 7, resp, &len, 1000) :
				     ts_mbap_recv(fd, 1, 7, resp, &len, 1000));
			ASSERT_EQ(len, 4);
			ASSERT_EQ(resp[2], 0x12);
			ASSERT_EQ(resp[3], 0x34);
		}
		ts_defer_close_fd(&fd);
		elk_remove_endpoint(ts_ctx, endpoint);
	}
}

#if WITH_TLS
TEST(ApiPortZeroReportsThePortOfATlsEndpoint)
{
	elk_endpoint_t	o   = { 0 };
	elk_endpoint_t	got;
	const char*		endpoint = NULL;
	elk_point_t		p = holding(0, 1);
	int			fd;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "ep"), ELK_OK);
	o.link.tcp.any_port                           = true;
	o.name                             = "ep";
	o.link.tcp.tls.enabled                    = true;
	o.link.tcp.tls.certificate                = "tests/tls/server.pem";
	o.link.tcp.tls.private_key                = "tests/tls/server.key";
	o.link.tcp.tls.ca_certificate             = "tests/tls/ca.pem";
	ASSERT_MSG(ts_endpoint_create(ts_ctx, &o, &endpoint) == ELK_OK, "%s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_get_endpoint_options(ts_ctx, endpoint, &got), ELK_OK);
	ASSERT(got.link.tcp.port != 0);
	fd = ts_connect_loopback(got.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	elk_remove_endpoint(ts_ctx, endpoint);
}
#endif

TEST(ApiAnyUnitAllowsOnlyOneDeviceAndShowsInInfo)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } });
	elk_device_info_t	info;

	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "a", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "b", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "a", &info) == ELK_OK && !info.modbus.any_unit);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "a", true), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "a", &info) == ELK_OK && info.modbus.any_unit);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "b", true) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "a", true), ELK_OK);	/* idempotent */
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "b", false), ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "a", false), ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "b", true), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "b", &info) == ELK_OK && info.modbus.any_unit);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, NULL, true) != ELK_OK);

	/* Devices of separate endpoints may each answer every unit id, as in a config (#199). */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "c", .ids = { ELK_MODBUS_UNIT(3) } }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_any_unit(ts_ctx, "c", true), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "c", "other"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "c", "ep"), ELK_ERR_INVALID);	/* b answers every unit id there */
	ASSERT(strstr(elk_last_error(ts_ctx), "both answer every unit id") != NULL);
	ASSERT_EQ(ts_device_endpoint_at(ts_ctx, "c", 1), NULL);
}

#if WITH_CONFIG

TEST(ApiPointInfoSaysWhatDrivesThePoint)
{
	elk_point_info_t info;

	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_TEXT,
				  "(device \"dev-5\" (id (modbus 5))"
				  " (point \"plain\" (id (modbus (holding 0))) (static 1))"
				  " (point \"noisy\" (id (modbus (holding 1))) (static 1) (noise (amplitude 2)))"
				  " (point \"out\" (id (modbus (holding 2))) (static 0))"
				  " (machine m (initial idle) (state idle (on-enter (set! (holding 2) 3)))))", NULL), ELK_OK);
	ASSERT_EQ(elk_point_info(ts_ctx, "dev-5", "plain", &info), ELK_OK);
	ASSERT_EQ(info.driver, ELK_POINT_DRIVER_KIND);
	ASSERT_EQ(elk_point_info(ts_ctx, "dev-5", "noisy", &info), ELK_OK);
	ASSERT_EQ(info.driver, ELK_POINT_DRIVER_NOISE);
	ASSERT_EQ(info.point.kind, ELK_POINT_STATIC);
	ASSERT_EQ(elk_point_info(ts_ctx, "dev-5", "out", &info), ELK_OK);
	ASSERT_EQ(info.driver, ELK_POINT_DRIVER_MACHINE);
}

TEST(ApiRemovePointIsRefusedOnADeviceWithMachines)
{
	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_TEXT,
				  "(device \"dev-6\" (id (modbus 6))"
				  " (point \"plain\" (id (modbus (holding 0))) (static 1))"
				  " (point \"out\" (id (modbus (holding 2))) (static 0))"
				  " (machine m (initial idle) (state idle (on-enter (set! (holding 2) 3)))))", NULL), ELK_OK);
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev-6", "out"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "machine") != NULL);
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev-6", "plain"), ELK_ERR_INVALID);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "dev-6", "plain", &(double){ 0 }), ELK_OK);
}

TEST(ApiLoadsConfigText)
{
	double		v   = 0;

	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_TEXT, NULL, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_TEXT, "(device \"dev-3\" (id (modbus 3)) (point \"holding-0\" (id (modbus (holding 0))) (statik 1)))", NULL), ELK_ERR_CONFIG);
	ASSERT_EQ(ts_device_count(ts_ctx), (size_t)0);
	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_TEXT, "(device \"dev-3\" (id (modbus 3)) (point \"holding-0\" (id (modbus (holding 0))) (static 9)))", NULL), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev-3", ELK_MODBUS_HOLDING, 0, &v), ELK_OK);
	ASSERT_EQ(v, 9.0);
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, NULL, NULL), ELK_ERR_CONFIG);
}

TEST(ApiConfigErrorsStartWithTheirPosition)
{
	char		path[] = "/tmp/elk-api-XXXXXX";
	char		text[] = "(device \"dev-1\" (id (modbus 1)))\n(endpoint \"ep\"\n  (port 0))\n";
	char		want[128];
	int		cfd = mkstemp(path);

	DEFER(ts_defer_close_fd, &cfd);
	DEFER(ts_defer_unlink, path);
	ASSERT(cfd >= 0);
	ASSERT_EQ(write(cfd, text, strlen(text)), (ssize_t)strlen(text));

	/* From a file: FILE:LINE, then the message. */
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, path, NULL), ELK_ERR_CONFIG);
	snprintf(want, sizeof(want), "%s:3: (port 0): must be between 1 and 65535", path);
	ASSERT_MSG(strcmp(elk_last_error(ts_ctx), want) == 0, "got: %s", elk_last_error(ts_ctx));

	/* From text: line N. */
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_TEXT, text, NULL), ELK_ERR_CONFIG);
	ASSERT_MSG(strcmp(elk_last_error(ts_ctx), "line 3: (port 0): must be between 1 and 65535") == 0,
		   "got: %s", elk_last_error(ts_ctx));

	/* Not about a form: the text stays as it was. */
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, "/nonexistent/elk.scm", NULL), ELK_ERR_CONFIG);
	ASSERT_MSG(strcmp(elk_last_error(ts_ctx), "cannot read file '/nonexistent/elk.scm'") == 0,
		   "got: %s", elk_last_error(ts_ctx));
}

TEST(ApiLoadsConfigAndServesFromIt)
{
	char		path[] = "/tmp/elk-api-XXXXXX";
	char		text[256];
	int		cfd = mkstemp(path);
	elk_options_t	loaded;
	const char* endpoint;
	u16		port = ts_free_port();
	u8		resp[MODBUS_MAX_PDU];
	u32		len = 0;
	double		v = 0;
	int		fd;

	DEFER(ts_defer_close_fd, &cfd);
	DEFER(ts_defer_unlink, path);
	ASSERT_EQ(cfd >= 0 && ts_ctx != NULL);
	snprintf(text, sizeof(text),
		 "(endpoint \"ep\" (port %u))\n(device \"cfg\" (id (modbus 4)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0))) (static 77)))\n", port);
	ASSERT_EQ(write(cfd, text, strlen(text)), (ssize_t)strlen(text));

	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, "/nonexistent/elk.scm", NULL) != ELK_OK && elk_last_error(ts_ctx)[0]);
	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "cfg", ELK_MODBUS_HOLDING, 0, &v) == ELK_OK && v == 77);

	/* Building the same description a second time into this context is not possible: a build makes a context. */
	ASSERT_EQ(ts_device_count(ts_ctx), (size_t)1);

	/* Devices built in code list the config's endpoint name to be served next to the loaded ones. */
	{
		elk_add_device(ts_ctx, &(elk_device_t){ .name = "extra", .ids = { ELK_MODBUS_UNIT(5) } });
		elk_point_t p = holding(0, 5);

		ASSERT_EQ(elk_device_add_point(ts_ctx, "extra", &p), ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "extra", "ep"), ELK_OK);
	}
	ts_endpoint_create_from_config(ts_ctx, &loaded, &endpoint);
	ASSERT_EQ(endpoint != NULL);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 5, 1, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd));
	ASSERT_EQ(ts_mbap_recv(fd, 5, 1, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[3] == 5);
	ASSERT_EQ(ts_mbap_send(fd, 4, 2, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(ts_ctx, fd));
	ASSERT_EQ(ts_mbap_recv(fd, 4, 2, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[3] == 77);
}
#else
TEST(ApiConfigFunctionsFailWithoutConfigSupport)
{

	ASSERT_EQ(ts_ctx != NULL);
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_FILE, "/nonexistent/elk.scm", NULL) != ELK_OK);
	ASSERT_EQ(elk_last_error(ts_ctx), "built without config support");
	ASSERT_EQ(elk_last_error(ts_ctx), "built without config support");
}
#endif

#ifndef _WIN32	/* fd mode does not exist on Windows */
TEST(ApiServesAnExistingFdInRtuAndAsciiModes)
{
	static const transport_t modes[] = { XPORT_RTU_FD, XPORT_ASCII_FD };

	for (u32 i = 0; i < 2; i++)
	{
		bool		ascii = modes[i] == XPORT_ASCII_FD;
		elk_t*	ctx = NULL;
		elk_create(&ctx);
		DEFER(ts_defer_destroy, &ctx);
		elk_add_device(ctx, &(elk_device_t){ .name = "fd", .ids = { ELK_MODBUS_UNIT(3) } });
		elk_point_t	p = holding(0, 0xABCD);
		elk_endpoint_t o = { 0 };
		const char* endpoint;
		int		pair[2];
		u8		resp[MODBUS_MAX_PDU];
		u8		addr = 0;
		u32		len = 0;
		bool		sent;

		ASSERT_EQ(elk_device_add_point(ctx, "fd", &p) == ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ctx, "fd", "ep"), ELK_OK);
		ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
		DEFER(ts_defer_close_fd, &pair[0]);
		DEFER(ts_defer_close_fd, &pair[1]);
		ts_endpoint_transport(&o, modes[i]);
		o.name = "ep";
		o.link.fd.fd = pair[1];
		o.modbus.frame_gap_ms = 2;
		ts_endpoint_create(ctx, &o, &endpoint);
		ASSERT_EQ(endpoint != NULL);
		sent = ascii ? ts_ascii_send(pair[0], 3, READ_HOLDING, sizeof(READ_HOLDING), true) :
			       ts_rtu_send(pair[0], 3, READ_HOLDING, sizeof(READ_HOLDING), true);
		ASSERT_EQ(sent);
		ASSERT_EQ(pump(ctx, pair[0]));
		if (ascii)
			ASSERT_EQ(ts_ascii_recv_response(pair[0], &addr, resp, &len, 500, true));
		else
			ASSERT_EQ(ts_rtu_recv(pair[0], &addr, resp, &len, 500, true));
		ASSERT_EQ(addr == 3 && len == 4 && resp[2] == 0xAB && resp[3] == 0xCD);

		(void)elk_stop_endpoint(ctx, endpoint);
		ASSERT_EQ(elk_run(ctx), ELK_STOPPED);	/* returns at once */
		elk_remove_endpoint(ctx, endpoint);
		ASSERT_EQ(write(pair[1], "x", 1), 1);		/* the fd stayed ours */
	}
}
#endif

typedef struct sink_t sink_t;
struct sink_t
{
	unsigned		count;
	elk_log_level_t	level;
	char			last[256];
};

static void
sink_fn(void* user, elk_log_level_t level, const char* message)
{
	sink_t* s = user;

	s->count++;
	s->level = level;
	snprintf(s->last, sizeof(s->last), "%s", message);
}

/* The sink and the level are process-wide and the sink points into the test's frame. */
static void
reset_log(void* unused)
{
	(void)unused;
	elk_set_log_sink(NULL, NULL);
	elk_set_log_level(ELK_LOG_INFO);
}

TEST(ApiLogSinkReceivesServerLogs)
{
	sink_t		sink = { 0 };
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_point_t	p = holding(0, 1);
	elk_endpoint_t o = { 0 };
	const char* endpoint;

	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "ep"), ELK_OK);
	o.name = "ep";
	o.link.tcp.port = ts_free_port();
	DEFER(reset_log, NULL);
	elk_set_log_sink(sink_fn, &sink);
	ts_endpoint_create(ts_ctx, &o, &endpoint);
	ASSERT_EQ(endpoint != NULL);
	ASSERT_EQ(sink.count >= 1 && sink.level == ELK_LOG_INFO);
	ASSERT_EQ(strstr(sink.last, "listening") != NULL);

	/* Below the level nothing is delivered; closing logs at INFO. */
	elk_set_log_level(ELK_LOG_WARN);
	{
		unsigned before = sink.count;

		elk_remove_endpoint(ts_ctx, endpoint);
		ASSERT_EQ(sink.count, before);
	}
}

TEST(ApiRtuTimingMatchesTheServer)
{
	uint32_t t35 = 99;
	uint32_t gap = 99;

	elk_modbus_rtu_timing(9600, 0, &t35, &gap);
	ASSERT_EQ(t35 == 4011 && gap == 5);
	elk_modbus_rtu_timing(19200, 0, &t35, &gap);
	ASSERT_EQ(t35 == 2006 && gap == 3);
	elk_modbus_rtu_timing(115200, 0, &t35, &gap);
	ASSERT_EQ(t35 == 1750 && gap == 2);
	elk_modbus_rtu_timing(9600, 12, &t35, &gap);	/* an explicit gap wins over the baud */
	ASSERT_EQ(t35 == 4011 && gap == 12);
	elk_modbus_rtu_timing(0, 0, &t35, &gap);		/* unknown baud: the default gap */
	ASSERT_EQ(t35 == 0 && gap == 20);
	elk_modbus_rtu_timing(9600, 0, NULL, &gap);
	elk_modbus_rtu_timing(9600, 0, &t35, NULL);
	ASSERT_EQ(gap == 5 && t35 == 4011);
}

TEST(ApiRejectsEndpointIdWithOtherCharacters)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o        = { 0 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	o.name = "Main_Line";
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dev", "Main_Line"), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_ERR_INVALID);
	ASSERT_EQ(endpoint == NULL && strstr(elk_last_error(ts_ctx), "endpoint name must be 1 to 31") != NULL);
}

TEST(ApiRemovePointFreesItsAddressesAndKeepsTheOthers)
{
	elk_point_t	a = holding(0, 10);
	elk_point_t	b = holding(1, 20);
	elk_point_t	c = holding(2, 30);
	elk_point_t	lag = { .name = "lag", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 1), .type = ELK_TYPE_U16,
				.kind = ELK_POINT_LAG, .lag = { .target_point = "holding-2", .tau_ms = 1000 } };
	elk_value_t	value = { 0 };
	elk_device_info_t info;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &a), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &b), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &c), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &lag), ELK_OK);

	/* A point a lag follows stays; the lag itself can go first. */
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev", "holding-2"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "follows") != NULL);
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev", "lag"), ELK_OK);

	/* The middle point goes: its address is free, the others still answer by name and by address. */
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev", "holding-1"), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "dev", &info), ELK_OK);
	ASSERT_EQ(info.point_count[ELK_MODBUS_HOLDING], 2);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "dev", "holding-1", &(double){ 0 }) != ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 1, &(double){ 0 }) != ELK_OK);
	value.type = ELK_TYPE_U16;
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", "holding-2", &value), ELK_OK);
	ASSERT_EQ(value.value.as_u16, 30);
	ASSERT_EQ(ts_set_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 2, 31), ELK_OK);	/* the address map moved with the point */
	ASSERT_EQ(ts_get_point_number(ts_ctx, "dev", "holding-2", &(double){ 0 }), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, &(double){ 0 }), ELK_OK);

	/* Gone twice, unknown, NULL; the address and the name can be used again. */
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev", "holding-1"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "dev", NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_remove_point(ts_ctx, "nope", "holding-0"), ELK_ERR_INVALID);
	b = holding(1, 99);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &b), ELK_OK);
	ASSERT_EQ(ts_get_point_number(ts_ctx, "dev", "holding-1", &(double){ 0 }), ELK_OK);
}

TEST(ApiAddPointRejectsLagWithoutTargetPoint)
{
	elk_point_t	lag    = { .name = "lag", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 1), .type = ELK_TYPE_U16,
				   .kind = ELK_POINT_LAG,
				   .lag = { .target_point = "later", .tau_ms = 1000 } };
	elk_point_t	later  = { .name = "later", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 7), .type = ELK_TYPE_U16 };
	elk_point_t	got;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &lag), ELK_ERR_INVALID);	/* the target comes first */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "lag target 'later'") != NULL);
	lag.lag.target_point = "lag";	/* not itself either */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &lag), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &later), ELK_OK);
	lag.lag.target_point = "later";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &lag), ELK_OK);
	ASSERT_EQ(ts_point_at(ts_ctx, "dev", 1, &got), true);
	ASSERT_EQ(strcmp(got.lag.target_point, "later"), 0);
}

TEST(ApiRemoveDeviceNeedsItsEndpointRemovedFirst)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o        = { 0 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "first", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "second", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "first", "ep"), ELK_OK);
	o.name   = "ep";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);

	ASSERT_EQ(elk_remove_device(ts_ctx, "first"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "device 'first' is served by an open endpoint") != NULL);
	ASSERT_EQ(ts_device_count(ts_ctx), 2);
	elk_remove_endpoint(ts_ctx, endpoint);

	ASSERT_EQ(elk_remove_device(ts_ctx, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remove_device(ts_ctx, "nobody"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remove_device(ts_ctx, "first"), ELK_OK);
	ASSERT_EQ(ts_device_count(ts_ctx), 1);
	ASSERT_EQ(strcmp(ts_device_at(ts_ctx, 0), "second"), 0);
	/* The unit id and the name are free again. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "first", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(ts_device_count(ts_ctx), 2);
	ASSERT_EQ(strcmp(ts_device_at(ts_ctx, 1), "first"), 0);
	/* A device that is a member of no endpoint goes with the endpoint's devices left alone. */
	ASSERT_EQ(elk_remove_device(ts_ctx, "second"), ELK_OK);
	ASSERT_EQ(strcmp(ts_device_at(ts_ctx, 0), "first"), 0);
}

TEST(ApiBindingsCanBeListedAndDropped)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	o        = { 0 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "a", "one"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "a", "two"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "b", "one"), ELK_OK);
	o.name   = "one";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(strcmp(ts_endpoint_device_at(ts_ctx, endpoint, 0), "a"), 0);
	ASSERT_EQ(strcmp(ts_endpoint_device_at(ts_ctx, endpoint, 1), "b"), 0);
	ASSERT(ts_endpoint_device_at(ts_ctx, endpoint, 2) == NULL);

	/* An open endpoint keeps its devices, so its binding stays; the other one can go. */
	ASSERT_EQ(elk_device_remove_endpoint(ts_ctx, "a", "one"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "endpoint 'one' serves device 'a'") != NULL);
	ASSERT_EQ(elk_device_remove_endpoint(ts_ctx, "a", "two"), ELK_OK);
	ASSERT_EQ(strcmp(ts_device_endpoint_at(ts_ctx, "a", 0), "one"), 0);
	ASSERT(ts_device_endpoint_at(ts_ctx, "a", 1) == NULL);
	ASSERT_EQ(elk_device_remove_endpoint(ts_ctx, "a", "two"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_remove_endpoint(ts_ctx, NULL, "two"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_remove_endpoint(ts_ctx, "a", NULL), ELK_ERR_INVALID);

	/* Once the endpoint is gone the binding can be dropped, and the next endpoint skips the device. */
	elk_remove_endpoint(ts_ctx, endpoint);
	ASSERT(ts_endpoint_device_at(ts_ctx, endpoint, 0) == NULL);
	ASSERT_EQ(elk_device_remove_endpoint(ts_ctx, "a", "one"), ELK_OK);
	ASSERT(ts_device_endpoint_at(ts_ctx, "a", 0) == NULL);
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(strcmp(ts_endpoint_device_at(ts_ctx, endpoint, 0), "b"), 0);
	ASSERT(ts_endpoint_device_at(ts_ctx, endpoint, 1) == NULL);
}

TEST(ApiPointsCarryAnEngineeringUnit)
{
	elk_point_t	p   = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_F32,
				.unit = "m3/h" };
	elk_point_t	back;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	p.name = "q";
	p.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	p.ids[0].address = 2;
	p.unit  = NULL;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(ts_point_at(ts_ctx, "dev", 0, &back), true);
	ASSERT_EQ(strcmp(back.unit, "m3/h"), 0);
	ASSERT_EQ(ts_point_at(ts_ctx, "dev", 1, &back), true);
	ASSERT(back.unit == NULL);

	/* It describes a number: bool, string and clock points refuse it, and it has a size limit. */
	p = (elk_point_t){ .name = "pt16", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL, .unit = "bar" };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "needs a numeric point") != NULL);
	p = (elk_point_t){ .name = "pt17", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_STRING, .length = 2,
			   .unit = "bar" };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_ERR_INVALID);
	p = (elk_point_t){ .name = "pt18", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U16,
			   .kind = ELK_POINT_CLOCK, .clock.field = ELK_CLOCK_SECOND, .unit = "s" };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_ERR_INVALID);
	p = (elk_point_t){ .name = "pt19", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U16,
			   .unit = "0123456789abcdef" };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "longer than 15 bytes") != NULL);
	p.unit = "0123456789abcde";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
}

TEST(ApiRangedPointsKeepTheirLimitsAndStart)
{
	elk_point_t	back;
	double		out = 0;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);

	/* Distinct min, start and max, so a reader that mixes up the shared bytes of `value` fails. */
	elk_point_t	u = { .name = "u", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .ranged = true,
			      .range.as_u16 = { .min = 10, .max = 90, .start = 37 } };
	elk_point_t	f = { .name = "f", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 2), .type = ELK_TYPE_F32, .ranged = true,
			      .range.as_f32 = { .min = -1.5f, .max = 8.5f, .start = 2.25f } };
	elk_point_t	r = { .name = "r", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 4), .type = ELK_TYPE_S16, .ranged = true,
			      .kind = ELK_POINT_RAMP, .ramp = { .from = -5, .to = 5, .step = 1, .every_ms = 100 },
			      .range.as_s16 = { .min = -10, .max = 10, .start = 0 } };

	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &u), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &f), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &r), ELK_OK);
	ASSERT_EQ(ts_point_at(ts_ctx, "dev", 0, &back), true);
	ASSERT_EQ(back.type, ELK_TYPE_U16);
	ASSERT_EQ(back.ranged, true);
	ASSERT_EQ(back.range.as_u16.min, 10);
	ASSERT_EQ(back.range.as_u16.start, 37);
	ASSERT_EQ(back.range.as_u16.max, 90);
	ASSERT_EQ(ts_point_at(ts_ctx, "dev", 1, &back), true);
	ASSERT_EQ(back.range.as_f32.min, -1.5f);
	ASSERT_EQ(back.range.as_f32.start, 2.25f);
	ASSERT_EQ(ts_point_at(ts_ctx, "dev", 2, &back), true);
	ASSERT_EQ(back.kind, ELK_POINT_RAMP);
	ASSERT_EQ(back.range.as_s16.start, 0);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, &out), ELK_OK);
	ASSERT_EQ(out, 37.0);

	/* A plain type is not a flagged one: the register codecs refuse the flag. */


	/* What the build refuses. */
	elk_point_t	bad = u;

	bad.name = "bad";
	bad.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	bad.ids[0].address = 10;
	bad.range.as_u16 = (__typeof__(bad.range.as_u16)){ .min = 50, .max = 40, .start = 45 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "min <= max") != NULL);
	bad.range.as_u16 = (__typeof__(bad.range.as_u16)){ .min = 10, .max = 90, .start = 91 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "start value is outside the range") != NULL);
	bad = r;
	bad.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	bad.ids[0].address = 10;
	bad.ramp.to = 11;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "ramp from and to") != NULL);
	bad = (elk_point_t){ .name = "pt20", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U16, .ranged = true,
			     .kind = ELK_POINT_SINE, .sine = { .offset = 50, .amplitude = 45, .period_ms = 1000 },
			     .range.as_u16 = { .min = 10, .max = 90 } };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "sine offset +- amplitude") != NULL);
	bad.sine.amplitude = 40;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_OK);
	bad = (elk_point_t){ .name = "pt21", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 11), .type = ELK_TYPE_U16, .ranged = true,
			     .kind = ELK_POINT_LAG, .lag = { .target = 95, .tau_ms = 1000 },
			     .range.as_u16 = { .min = 10, .max = 90 } };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "lag goal") != NULL);
	bad.lag.target  = 50;
	bad.lag.has_initial = true;
	bad.lag.initial = 5;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "lag initial") != NULL);
	bad = (elk_point_t){ .name = "pt22", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL, .ranged = true };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
	bad = (elk_point_t){ .name = "pt23", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 12), .type = (elk_value_type_t)0x200 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &bad), ELK_ERR_INVALID);
}

TEST(ApiHostWritesAndTheModelStayInsideARange)
{
	elk_point_t	level = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .name = "level",
				  .type = ELK_TYPE_U16, .ranged = true,
				  .range.as_u16 = { .min = 10, .max = 90, .start = 37 } };
	elk_point_t	noisy = { .name = "noisy", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 2), .type = ELK_TYPE_U16, .ranged = true,
				  .kind = ELK_POINT_RAMP, .ramp = { .from = 20, .to = 80, .step = 1, .every_ms = 10 },
				  .noise = { .amplitude = 60, .every_ms = 1 },
				  .range.as_u16 = { .min = 10, .max = 90 } };
	uint16_t	regs[1];
	double		value = 0;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &level), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &noisy), ELK_OK);

	regs[0] = 95;
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, 1, regs), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "outside its range") != NULL);
	ASSERT_EQ(ts_set_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, 9), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "outside the range") != NULL);
	ASSERT_EQ(ts_set_point_number(ts_ctx, "dev", "level", 91), ELK_ERR_INVALID);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, &value), ELK_OK);
	ASSERT_EQ(value, 37.0);
	regs[0] = 90;
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, 1, regs), ELK_OK);
	ASSERT_EQ(ts_set_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, 10), ELK_OK);
	ASSERT_EQ(ts_set_point_number(ts_ctx, "dev", "level", 55), ELK_OK);

	/* A ramp with noise much wider than its range saturates at the limits instead of leaving them. */
	for (int i = 0; i < 50; i++)
	{
		ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 2, 1, regs), ELK_OK);
		ASSERT(regs[0] >= 10 && regs[0] <= 90);
		usleep(3000);
	}
}

TEST(ApiRemovedDevicesAreReusedAndStartClean)
{
	elk_point_t	p   = { .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 7), .type = ELK_TYPE_U16, .name = "tank-level" };
	elk_device_info_t info;
	uint16_t	word = 0;

	/* A device is megabytes of tables, so the removed one is taken again instead of a new one. */
	device_t*	before = NULL;

	for (int i = 0; i < 200; i++)
	{
		ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "again", .ids = { ELK_MODBUS_UNIT(5) } }), ELK_OK);
		ASSERT_EQ(i == 0 || find_device_named(ts_ctx, "again") == before);
		before = find_device_named(ts_ctx, "again");
		ASSERT_EQ(elk_device_info(ts_ctx, "again", &info), ELK_OK);
		ASSERT_EQ(info.point_count[ELK_MODBUS_HOLDING], 0);
		ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "again", ELK_MODBUS_HOLDING, 7, 1, &word), ELK_ERR_INVALID);	/* nothing of the last one */
		ASSERT_EQ(elk_device_add_point(ts_ctx, "again", &p), ELK_OK);
		ASSERT_EQ(ts_set_number(ts_ctx, "again", ELK_MODBUS_HOLDING, 7, 321), ELK_OK);
		ASSERT_EQ(elk_remove_device(ts_ctx, "again"), ELK_OK);
	}
	ASSERT_EQ(ts_device_count(ts_ctx), 0);
}

TEST(ApiRemoveRemoteKeepsTheOthersAndRefusesWhileADeviceUsesIt)
{
	elk_client_options_t	co      = { 0 };
	elk_remote_info_t	info;
	elk_device_info_t	dinfo;

	co.link.tcp.port = 1;
	ASSERT_EQ(elk_add_remote(ts_ctx, "one", &co, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(elk_add_remote(ts_ctx, "two", &co, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(elk_add_remote(ts_ctx, "three", &co, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "gw", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_set_gateway(ts_ctx, "gw", &(elk_modbus_gateway_t){ .remote = "two", .unit = 0 }), ELK_OK);

	ASSERT_EQ(elk_remove_remote(ts_ctx, "two"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "remote 'two' is used by device 'gw'") != NULL);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "nope"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remove_remote(ts_ctx, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remove_remote(NULL, "one"), ELK_ERR_INVALID);

	ASSERT_EQ(elk_remove_remote(ts_ctx, "one"), ELK_OK);
	ASSERT_EQ(ts_remote_count(ts_ctx), 2);
	ASSERT_EQ(elk_remote_info(ts_ctx, "one", &info), ELK_ERR_INVALID);
	ASSERT_EQ(ts_remote_info_at(ts_ctx, 0, &info), ELK_OK);
	ASSERT_EQ(info.name, "two");
	ASSERT_EQ(ts_remote_info_at(ts_ctx, 1, &info), ELK_OK);
	ASSERT_EQ(info.name, "three");
	ASSERT_EQ(ts_remote_info_at(ts_ctx, 2, &info), ELK_ERR_INVALID);
	/* The gateway still names its own remote: the others do not move into the freed place. */
	ASSERT_EQ(elk_remove_remote(ts_ctx, "three"), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "gw", &dinfo), ELK_OK);
	ASSERT_EQ(dinfo.modbus.gateway.remote, "two");

	ASSERT_EQ(elk_remove_device(ts_ctx, "gw"), ELK_OK);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "two"), ELK_OK);
	ASSERT_EQ(ts_remote_count(ts_ctx), 0);
	/* Adding and removing again and again does not run out of places. */
	for (int i = 0; i < 3 * ELK_MAX_REMOTES; i++)
	{
		ASSERT_EQ(elk_add_remote(ts_ctx, "again", &co, &ELK_MODBUS_UNIT(1)), ELK_OK);
		ASSERT_EQ(elk_remove_remote(ts_ctx, "again"), ELK_OK);
	}
	ASSERT_EQ(ts_remote_count(ts_ctx), 0);
}

TEST(ApiFailuresSetOutToNullAndKeepText)
{
	const char*	endpoint = (const char*)1;
	elk_endpoint_t	o      = { 0 };
	uint16_t		words[1];

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "this name is much too long for a device, it has more than 63 bytes", .ids = { ELK_MODBUS_UNIT(1) } }),
		  ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "must be 1 to 63") != NULL);
	o.name = "ep";
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_ERR_INVALID);	/* no devices */
	ASSERT_EQ(endpoint == NULL && strstr(elk_last_error(ts_ctx), "no devices") != NULL);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "ok", .ids = { ELK_MODBUS_UNIT(1) } }) == ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "ok", ELK_MODBUS_HOLDING, 0, 1, words), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "undefined") != NULL);
}

TEST(ApiEndpointCheckValidatesFaultsAsCreateDoes)
{
	static const elk_fault_t	error = { .kind = ELK_FAULT_ERROR, .percent = 100 };
	static const elk_fault_t	delay = { .kind = ELK_FAULT_DELAY, .percent = 100, .delay_ms = 10 };
	static const elk_fault_t	no_delay = { .kind = ELK_FAULT_DELAY, .percent = 100 };
	static const elk_fault_t	disconnect = { .kind = ELK_FAULT_DISCONNECT, .percent = 100 };
	const struct
	{
		const elk_fault_t*	fault;
		transport_t		transport;
		const char*		message;
	} cases[] = {
		{ &error, XPORT_TCP, "faults[0]: an endpoint fault is one of" },
		{ &no_delay, XPORT_TCP, "faults[0]: delay_ms must be" },
		{ &disconnect, XPORT_UDP, "faults[0]: disconnect is not valid" },
		{ &delay, XPORT_TCP, NULL },
		{ &disconnect, XPORT_TCP, NULL },
	};

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "chk", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "chk", "ep") == ELK_OK);
	for (u32 i = 0; i < ARRAY_COUNT(cases); i++)
	{
		elk_endpoint_t	o = { 0 };
		const char*		endpoint = NULL;
		elk_result_t		expected = cases[i].message ? ELK_ERR_INVALID : ELK_OK;

		o.name		= "ep";
		ts_endpoint_transport(&o, cases[i].transport);
		o.link.tcp.any_port		= true;
		o.faults	= cases[i].fault;
		o.fault_count	= 1;
		ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), expected);
		if (cases[i].message)
			ASSERT_MSG(strstr(elk_last_error(ts_ctx), cases[i].message), "check: %s", elk_last_error(ts_ctx));
		ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), expected);
		if (cases[i].message)
			ASSERT_MSG(strstr(elk_last_error(ts_ctx), cases[i].message), "create: %s", elk_last_error(ts_ctx));
		else
			elk_remove_endpoint(ts_ctx, endpoint);
	}
}

TEST(ApiServerCheckValidatesWithoutOpeningAnything)
{
	elk_point_t	p = holding(0, 1);
	elk_endpoint_t o = { 0 };
	const char* endpoint;

	ASSERT_EQ(ts_ctx != NULL);
	o.name = "ep";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && strstr(elk_last_error(ts_ctx), "no devices"));
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }), ELK_ERR_INVALID);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "chk", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "chk", &p) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "chk", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "chk", "busy"), ELK_OK);

	/* A port that is already in use passes the check, but not the create. */
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
	ts_endpoint_create(ts_ctx, &o, &endpoint);
	ASSERT_EQ(endpoint != NULL);
	o.name = "busy";		/* a fresh id: the port itself is in use */
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }), ELK_ERR_LISTEN);

	/* A missing serial device passes the check (nothing is opened) and fails on create. */
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.kind = ELK_LINK_SERIAL; o.framing = ELK_FRAMING_MODBUS_RTU;
	o.link.serial.path = "/nonexistent/ttyELK";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }) == ELK_ERR_SERIAL && strstr(elk_last_error(ts_ctx), "serial") != NULL);
	o.link.serial.path = NULL;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && strstr(elk_last_error(ts_ctx), "path"));
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }), ELK_ERR_INVALID);
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.kind = ELK_LINK_PTY;
	o.framing = ELK_FRAMING_MODBUS_RTU;
	o.link.serial.stop_bits = 3;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && strstr(elk_last_error(ts_ctx), "serial line"));
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.tcp.address = "01234567890123456789012345678901234567890123456789012345678901234567890123456789"
			 "01234567890123456789012345678901234567890123456789";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && strstr(elk_last_error(ts_ctx), "too long"));
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.kind = (elk_link_t)99;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && elk_last_error(ts_ctx)[0]);

	/* TLS files are loaded for the check (unreadable here, or a build without TLS). */
	o = (elk_endpoint_t){ 0 };
	o.name = "busy";
	o.link.tcp.tls.enabled = true;
	o.link.tcp.tls.certificate = "/nonexistent/cert.pem";
	o.link.tcp.tls.private_key = "/nonexistent/key.pem";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && elk_last_error(ts_ctx)[0]);
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &(const char*){ NULL }), ELK_ERR_LISTEN);
#if WITH_TLS
	o.link.tcp.tls.certificate = "tests/tls/server.pem";
	o.link.tcp.tls.private_key = "tests/tls/server.key";
	o.link.tcp.tls.ca_certificate = "tests/tls/ca.pem";
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
	o.link.tcp.tls.ca_certificate = NULL;	/* client certificates are required by default */
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o) != ELK_OK && strstr(elk_last_error(ts_ctx), "CA"));
	o.link.tcp.tls.optional_client_certificate = true;
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &o), ELK_OK);
#endif
}

#if WITH_CONFIG
static bool
write_config(char* path, const char* text)
{
	int fd = mkstemp(path);
	bool ok = fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text);

	if (fd >= 0)
		close(fd);
	ts_defer_remove(path);	/* the file lives until the calling test ends */
	return ok;
}

TEST(ApiConfigServerOptionsRoundTrip)
{
	char		path[] = "/tmp/elk-api-XXXXXX";
	elk_t*	ctx = NULL;
	elk_endpoint_t o;
	elk_options_t loaded;
	elk_create(&ctx);
	DEFER(ts_defer_destroy, &ctx);

	ASSERT_EQ(ctx != NULL);
	ASSERT_EQ(write_config(path,
		"(endpoint \"ep\" (link serial) (modbus rtu (strict-t15 on) (broadcast-execute on)) (path \"/dev/ttyUSB9\") (baud 19200)\n        (parity even) (stop-bits 2)\n        (seed 42))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n"));
	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 1);
	o = loaded.endpoints[0];
	ASSERT_EQ(o.link.kind == ELK_LINK_SERIAL && o.framing == ELK_FRAMING_MODBUS_RTU && strcmp(o.link.serial.path, "/dev/ttyUSB9") == 0);
	ASSERT_EQ(o.link.serial.baud == 19200 && o.modbus.frame_gap_ms == 0 && o.seed == 42);
	ASSERT_EQ(o.link.serial.data_bits == 8 && o.link.serial.parity == ELK_PARITY_EVEN && o.link.serial.stop_bits == 2);
	ASSERT_EQ(o.modbus.strict_t15 && o.modbus.broadcast_execute);

	ts_defer_destroy(&ctx);	/* the DEFER above destroys the last one */
	elk_create(&ctx);
	strcpy(path, "/tmp/elk-api-XXXXXX");
	ASSERT_EQ(write_config(path,
		"(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyUSB8\") (data-bits 7) (parity even))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n"));
	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 1);
	o = loaded.endpoints[0];
	ASSERT_EQ(o.link.kind == ELK_LINK_SERIAL && o.framing == ELK_FRAMING_MODBUS_ASCII && o.link.serial.data_bits == 7 && o.link.serial.stop_bits == 1);

	ts_defer_destroy(&ctx);	/* the DEFER above destroys the last one */
	elk_create(&ctx);
	strcpy(path, "/tmp/elk-api-XXXXXX");
	ASSERT_EQ(write_config(path,
		"(endpoint \"ep\" (modbus ascii) (port 4321) (address \"0.0.0.0\") (idle-timeout-ms 1500))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n"));
	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 1);
	o = loaded.endpoints[0];
	ASSERT_EQ(o.link.kind == ELK_LINK_TCP && o.framing == ELK_FRAMING_MODBUS_ASCII && o.link.tcp.port == 4321 && o.link.tcp.idle_timeout_ms == 1500);
	ASSERT_EQ(strcmp(o.link.tcp.address, "0.0.0.0") == 0);
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);

#if WITH_TLS
	ts_defer_destroy(&ctx);	/* the DEFER above destroys the last one */
	elk_create(&ctx);
	strcpy(path, "/tmp/elk-api-XXXXXX");
	ASSERT_EQ(write_config(path,
		"(endpoint \"ep\" (port 4802) (tls (certificate \"tests/tls/server.pem\")\n  (private-key \"tests/tls/server.key\") (ca-certificate \"tests/tls/ca.pem\")\n  (handshake-timeout-ms 777) (min-version tls1.3)))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n"));
	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 1);
	o = loaded.endpoints[0];
	ASSERT_EQ(o.link.kind == ELK_LINK_TCP && o.framing == ELK_FRAMING_MODBUS_MBAP && o.link.tcp.port == 4802 && o.link.tcp.tls.enabled);
	ASSERT_EQ(o.link.tcp.tls.certificate, "tests/tls/server.pem");
	ASSERT_EQ(o.link.tcp.tls.private_key, "tests/tls/server.key");
	ASSERT_EQ(o.link.tcp.tls.ca_certificate, "tests/tls/ca.pem");
	ASSERT_EQ(o.link.tcp.tls.handshake_timeout_ms == 777 && !o.link.tcp.tls.optional_client_certificate);
	ASSERT_EQ(o.link.tcp.tls.min_version == ELK_TLS_1_3 && o.link.tcp.tls.ciphers_1_2 == NULL);
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);

	/* Without a CA and without required client certificates TLS still works. */
	ts_defer_destroy(&ctx);	/* the DEFER above destroys the last one */
	elk_create(&ctx);
	strcpy(path, "/tmp/elk-api-XXXXXX");
	ASSERT_EQ(write_config(path,
		"(endpoint \"ep\" (tls (certificate \"tests/tls/server.pem\")\n  (private-key \"tests/tls/server.key\") (require-client-certificate off)))\n(device \"dev-1\" (id (modbus 1)) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n"));
	ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	o = loaded.endpoints[0];
	ASSERT_EQ(o.link.tcp.tls.ca_certificate == NULL);
	ASSERT_EQ(elk_endpoint_check(ctx, &o), ELK_OK);
#endif
}

TEST(ApiEnumeratesDevicesAndDescribesThem)
{
	char		path[] = "/tmp/elk-api-XXXXXX";
	elk_device_info_t info;
	elk_point_t	p = holding(0, 1);

	ASSERT_EQ(ts_device_count(ts_ctx) == 0 && ts_device_at(ts_ctx, 0) == NULL);
	ASSERT_EQ(write_config(path,
		"(device \"meter\" (id (modbus 3)) (point \"coil-0\" (id (modbus (coil 0))) (static 1)) (point \"coil-1\" (id (modbus (coil 1))) (static 0)) (point \"discrete-5\" (id (modbus (discrete 5))) (static 1)) (point \"input-0\" (id (modbus (input 0))) (static 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 2)) (point \"holding-1\" (id (modbus (holding 1))) (static 3)) (point \"holding-2\" (id (modbus (holding 2))) (static 4)) (fault (kind delay) (percent 25) (delay-ms 40)) (fault (kind error) (code 6) (percent 10)) (fault (kind drop) (schedule (step (after-ms 100) (count 2)))) (fault (kind sensor-disconnect) (percent 100)))\n(device \"dev-9\" (id (modbus 9)) (point \"holding-0\" (id (modbus (holding 0)))) (point \"input-0\" (id (modbus (input 0))) (sine (offset 5) (amplitude 1) (period-ms 1000))))\n"));
	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_FILE, path, NULL), ELK_OK);
	{
		elk_add_device(ts_ctx, &(elk_device_t){ .name = "code", .ids = { ELK_MODBUS_UNIT(11) } });

		ASSERT_EQ(elk_device_add_point(ts_ctx, "code", &p), ELK_OK);
	}
	ASSERT_EQ(ts_device_count(ts_ctx), 3);
	ASSERT_EQ(ts_device_at(ts_ctx, 3), NULL);
	ASSERT_EQ(strcmp(ts_device_at(ts_ctx, 0), "meter"), 0);
	ASSERT_EQ(strcmp(ts_device_at(ts_ctx, 2), "code"), 0);

	ASSERT_EQ(elk_device_info(ts_ctx, ts_device_at(ts_ctx, 0), &info), ELK_OK);
	ASSERT_EQ(strcmp(info.name, "meter") == 0 && info.ids[0].protocol == ELK_PROTOCOL_MODBUS && info.ids[0].address == 3);
	ASSERT_EQ(info.point_count[ELK_MODBUS_COIL] == 2 && info.point_count[ELK_MODBUS_DISCRETE] == 1);
	ASSERT_EQ(info.point_count[ELK_MODBUS_INPUT] == 1 && info.point_count[ELK_MODBUS_HOLDING] == 3);
	{
		elk_fault_t	f;
		const char*	dev = ts_device_at(ts_ctx, 0);

		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_DELAY, &f), ELK_OK);
		ASSERT_EQ(f.percent == 25 && f.delay_ms == 40 && f.schedule_count == 0);
		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_ERROR, &f), ELK_OK);
		ASSERT_EQ(f.percent == 10 && f.modbus_exception == 6);
		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_DROP, &f), ELK_OK);
		ASSERT_EQ(f.schedule_count > 0 && f.percent == 0);
		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_SENSOR_DISCONNECT, &f), ELK_OK);
		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_CORRUPT_PDU, &f), ELK_ERR_INVALID);
		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_DISCONNECT, &f), ELK_ERR_INVALID);
		ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(dev), ELK_FAULT_RESTART, &f), ELK_ERR_INVALID);
	}

	ASSERT_EQ(elk_device_info(ts_ctx, ts_device_at(ts_ctx, 2), &info), ELK_OK);
	ASSERT_EQ(strcmp(info.name, "code") == 0 && info.point_count[ELK_MODBUS_HOLDING] == 1);
	ASSERT_EQ(elk_get_fault(ts_ctx, TS_DEVICE(ts_device_at(ts_ctx, 2)), ELK_FAULT_DELAY, &(elk_fault_t){ 0 }) != ELK_OK && elk_device_info(ts_ctx, NULL, &info) != ELK_OK);
	{
		elk_point_t pt;
		uint32_t       n = 0;

		/* 7 points in definition order (two coils, discrete, input, three holding), then the end. */
		while (ts_point_at(ts_ctx, ts_device_at(ts_ctx, 0), n, &pt))
			n++;
		ASSERT_EQ(n, 7);
		ASSERT_EQ(ts_point_at(ts_ctx, ts_device_at(ts_ctx, 0), 0, &pt));
		ASSERT_EQ(pt.ids[0].space == ELK_MODBUS_COIL && pt.ids[0].address == 0 && pt.type == ELK_TYPE_BOOL);
		ASSERT_EQ(ts_point_at(ts_ctx, ts_device_at(ts_ctx, 0), 6, &pt));
		ASSERT_EQ(pt.ids[0].space == ELK_MODBUS_HOLDING && pt.ids[0].address == 2 && pt.type == ELK_TYPE_U16 &&
			  pt.kind == ELK_POINT_STATIC);
		ASSERT_EQ(ts_point_at(ts_ctx, ts_device_at(ts_ctx, 1), 1, &pt));
		ASSERT_EQ(pt.ids[0].space == ELK_MODBUS_INPUT && pt.kind == ELK_POINT_SINE);
		ASSERT_EQ(!ts_point_at(ts_ctx, NULL, 0, &pt) &&
			  !ts_point_at(ts_ctx, ts_device_at(ts_ctx, 0), 0, NULL));
	}
}

TEST(ApiLoadedConfigWithTwoAnyUnitDevicesOnOneEndpointDoesNotBuild)
{
	static const char	TEXT[] =
		"(endpoint \"ep\" (port 1601))\n"
		"(device \"a\" (id (modbus 1)) (any-unit on) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n"
		"(device \"b\" (id (modbus 2)) (any-unit on) (endpoints \"ep\") (point \"holding-0\" (id (modbus (holding 0)))))\n";

	ASSERT(ts_load_config(&ts_ctx, ELK_CONFIG_TEXT, TEXT, NULL) != ELK_OK);
	ASSERT_MSG(strstr(ts_load_error(), "every unit id") != NULL || strstr(ts_load_error(), "any-unit") != NULL, "%s",
		   ts_load_error());
}
#else
TEST(ApiConfigOptionsAreUnavailableWithoutConfigSupport)
{
	elk_options_t loaded = { .endpoint_count = 7 };

	ASSERT_EQ(ts_ctx != NULL && elk_load_config(ts_ctx, ELK_CONFIG_TEXT, "(device \"d\")", &loaded) != ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 0);
}
#endif

TEST(ApiDeviceValuesAreTaggedByTheTypeOfThePoint)
{
	elk_value_t	value = { 0 };
	char		text[16] = { 0 };

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &(elk_point_t){ .name = "pt24", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &(elk_point_t){ .name = "pt25", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U32 }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &(elk_point_t){ .name = "pt26", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 2), .type = ELK_TYPE_S16 }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &(elk_point_t){ .name = "pt27", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 3), .type = ELK_TYPE_F32 }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &(elk_point_t){ .name = "pt28", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 5), .type = ELK_TYPE_STRING,
							    .length = 2, .text = "AB" }), ELK_OK);

	/* A bit takes a bool or any number (nonzero is on) and reads back as a bool. */
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_COIL, 0), &ELK_BOOL(true), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_COIL, 0), &value), ELK_OK);
	ASSERT_EQ(value.type, ELK_TYPE_BOOL);
	ASSERT_EQ(value.value.as_bool, true);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_COIL, 0), &ELK_U16(0), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_COIL, 0), &value), ELK_OK);
	ASSERT_EQ(value.value.as_bool, false);

	/* A point reads back in its own type, whatever type was written. */
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0), &ELK_F64(4000000000.0), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0), &value), ELK_OK);
	ASSERT_EQ(value.type, ELK_TYPE_U32);
	ASSERT_EQ(value.value.as_u32, 4000000000u);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 2), &ELK_S64(-12), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 2), &value), ELK_OK);
	ASSERT_EQ(value.type, ELK_TYPE_S16);
	ASSERT_EQ(value.value.as_s16, -12);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 3), &ELK_F32(1.5f), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 3), &value), ELK_OK);
	ASSERT_EQ(value.type, ELK_TYPE_F32);
	ASSERT_EQ(value.value.as_f32, 1.5f);

	/* A string point takes and gives text, and only text. */
	value = (elk_value_t){ .type = ELK_TYPE_STRING, .text = text, .text_capacity = sizeof(text) };
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 5), &value), ELK_OK);
	ASSERT_EQ(text, "AB");
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 5), &ELK_TEXT("XY"), ELK_WRITE_HOST_OWNED), ELK_OK);
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 5), &value), ELK_OK);
	ASSERT_EQ(text, "XY");
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 5), &ELK_TEXT("TOO LONG"), ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 5), &ELK_U16(1), ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 3), &ELK_TEXT("1"), ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);
	value.text_capacity = 2;
	ASSERT_EQ(elk_device_read(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 5), &value), ELK_ERR_INVALID);

	/* Integers above 2^53 are refused, not rounded. */
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0), &ELK_U64(9007199254740993ull), ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0), &ELK_S64(-9007199254740993ll), ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_write(ts_ctx, "dev", ts_find_point(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0), NULL, ELK_WRITE_HOST_OWNED), ELK_ERR_INVALID);
}

TEST(ApiSixtyFourBitByteOrderAndStringPoints)
{
	elk_point_t	p;
	uint16_t	w[4] = { 0 };
	double		v = 0;
	char		text[16];

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "dev", .ids = { ELK_MODBUS_UNIT(1) } });

	p = (elk_point_t){ .name = "pt29", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U64,
			      .value.as_u64 = 4294967296ull, .byte_order = ELK_BYTES_LITTLE };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, 4, w), ELK_OK);
	ASSERT_EQ(w[0] == 0 && w[1] == 0x0100 && w[2] == 0 && w[3] == 0);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, &v) == ELK_OK && v == 4294967296.0);
	p = (elk_point_t){ .name = "pt30", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 4), .type = ELK_TYPE_F64,
			      .value.as_f64 = -2.5, .word_order = ELK_WORDS_LOW_FIRST };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(elk_modbus_device_read_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 4, 4, w), ELK_OK);
	ASSERT_EQ(w[0] == 0 && w[1] == 0 && w[2] == 0 && w[3] == 0xC004);
	p = (elk_point_t){ .name = "pt31", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 8), .type = ELK_TYPE_S64, .value.as_s64 = -1 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 8, &v) == ELK_OK && v == -1);

	p = (elk_point_t){ .name = "pt32", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 20), .type = ELK_TYPE_STRING,
			      .length = 4, .text = "SN-1234" };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p), ELK_OK);
	ASSERT_EQ(ts_get_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, text, sizeof(text)), ELK_OK);
	ASSERT_EQ(text, "SN-1234");
	ASSERT_EQ(ts_get_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, &v) != ELK_OK);	/* a string has no number */
	ASSERT_EQ(ts_set_number(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, 1) != ELK_OK);
	ASSERT_EQ(ts_get_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, text, 4) != ELK_OK);	/* too small */
	ASSERT_EQ(ts_get_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 0, text, sizeof(text)) != ELK_OK);	/* not a string */
	ASSERT_EQ(ts_set_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, "NEW"), ELK_OK);
	ASSERT_EQ(ts_get_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, text, sizeof(text)), ELK_OK);
	ASSERT_EQ(text, "NEW");
	ASSERT_EQ(ts_set_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, "123456789") != ELK_OK);	/* > 2*length */
	ASSERT_EQ(ts_set_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 21, "A") != ELK_OK);
	/* A client write still works and shows up in get_string. */
	w[0] = 0x4F4B;
	w[1] = w[2] = w[3] = 0;
	ASSERT_EQ(elk_modbus_device_write_registers(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, 4, w), ELK_OK);
	ASSERT_EQ(ts_get_text(ts_ctx, "dev", ELK_MODBUS_HOLDING, 20, text, sizeof(text)), ELK_OK);
	ASSERT_EQ(text, "OK");

	/* strings are limited to 1..123 registers and need a register table */
	p = (elk_point_t){ .name = "pt33", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 100), .type = ELK_TYPE_STRING };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK && strstr(elk_last_error(ts_ctx), "between 1 and 123"));
	p.length = 124;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);
	p = (elk_point_t){ .name = "pt34", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 100), .type = ELK_TYPE_STRING,
			      .length = 1, .text = "TOO LONG" };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);
	p = (elk_point_t){ .name = "pt35", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_STRING, .length = 1 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);
	p = (elk_point_t){ .name = "pt36", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 100), .type = ELK_TYPE_U16,
			      .byte_order = (elk_byte_order_t)7 };
	ASSERT_EQ(elk_device_add_point(ts_ctx, "dev", &p) != ELK_OK);
}

/* ---- host API for file records, FIFO queues and CANopen objects, and their hook ---- */

static struct target_log_t
{
	int		calls;
	elk_access_t	seen[8];
	uint16_t	values[8][4];
	uint8_t		data[8][4];
	int		veto_call;	/* 1-based call that answers `answer`; 0 = never */
	uint8_t		answer;
	bool		refresh;	/* reads: replace the target's content first */
} target_log;

static uint8_t
target_hook(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	(void)point;
	int	n = target_log.calls++;

	(void)user;
	if (n < 8)
	{
		target_log.seen[n] = *a;
		if (a->target == ELK_TARGET_FILE_RECORD &&
		    a->payload.file_record.values)
			memcpy(target_log.values[n], a->payload.file_record.values,
			       a->payload.file_record.count * sizeof(uint16_t));
		if (a->target == ELK_TARGET_CANOPEN &&
		    a->payload.canopen.data)
			memcpy(target_log.data[n], a->payload.canopen.data, a->payload.canopen.data_size);
	}
	if (target_log.veto_call == n + 1)
		return target_log.answer;
	if (target_log.refresh &&
	    a->kind == ELK_ACCESS_READ)
	{
		uint16_t	fifo[2]   = { 7, 8 };
		uint16_t	record[1] = { 99 };
		uint8_t		bytes[2]  = { 0xAB, 0xCD };

		if (a->target == ELK_TARGET_FIFO)
			(void)elk_device_set_fifo(ctx, device, (uint16_t)a->payload.fifo.address, 2, fifo);
		else if (a->target == ELK_TARGET_FILE_RECORD)
			(void)elk_device_write_file_records(ctx, device, a->payload.file_record.file, (uint16_t)a->payload.file_record.record, 1, record);
		else if (a->target == ELK_TARGET_CANOPEN)
			(void)elk_device_write_canopen(ctx, device, a->payload.canopen.node, a->payload.canopen.index, a->payload.canopen.subindex, 0, 2, bytes);
	}
	return 0;
}

static void
target_device(elk_t** ctx)
{
	uint16_t		file1[] = { 10, 20, 30 };
	uint16_t		file2[] = { 40 };
	uint16_t		fifo[]  = { 1, 2, 3 };
	uint8_t			obj[]   = { 1, 2, 3, 4 };

	elk_create(ctx);
	elk_add_device(*ctx, &(elk_device_t){ .name = "targets", .ids = { ELK_MODBUS_UNIT(1) } });
	ASSERT_EQ(elk_modbus_device_add_file_record(*ctx, "targets", &(elk_modbus_file_record_t){ .file = 1, .record = 0, .count = 3, .values = file1 }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(*ctx, "targets", &(elk_modbus_file_record_t){ .file = 2, .record = 5, .count = 1, .values = file2 }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_fifo(*ctx, "targets", &(elk_modbus_fifo_t){ .address = 0x0100, .count = 3, .values = fifo }), ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(*ctx, "targets", &(elk_modbus_canopen_object_t){ .node = 5, .index = 0x6041, .subindex = 0, .size = 4, .data = obj }), ELK_OK);
	memset(&target_log, 0, sizeof(target_log));
	ASSERT_EQ(ts_set_access_hook(*ctx, "targets", target_hook, NULL), ELK_OK);
}

TEST(ApiHostFileRecordFifoAndCanopenFunctions)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "host", .ids = { ELK_MODBUS_UNIT(1) } });
	uint16_t	in[3]  = { 1, 2, 3 };
	uint16_t	out[3] = { 0 };
	uint8_t		bin[4] = { 9, 8, 7, 6 };
	uint8_t		bout[4] = { 0 };

	/* file records */
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 3, .record = 10, .count = 3, .values = in }), ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 11, 2, out) == ELK_OK && out[0] == 2 && out[1] == 3);
	ASSERT_EQ(elk_device_write_file_records(ts_ctx, "host", 3, 10, 2, in + 1), ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 10, 3, out) == ELK_OK && out[0] == 2 && out[1] == 3 && out[2] == 3);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 3, .record = 12, .count = 2, .values = in }) != ELK_OK);	/* overlap */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "overlaps") != NULL);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 0, .record = 0, .count = 1, .values = in }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 4, .record = 9999, .count = 2, .values = in }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 4, .record = 0, .count = 0, .values = in }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 4, .record = 0, .count = 1, .values = NULL }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, NULL, &(elk_modbus_file_record_t){ .file = 4, .record = 0, .count = 1, .values = in }) != ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 12, 2, out) != ELK_OK);	/* record 13 is undefined */
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 9, 0, 1, out) != ELK_OK);
	ASSERT_EQ(elk_device_write_file_records(ts_ctx, "host", 3, 12, 2, in) != ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 12, 1, out) == ELK_OK && out[0] == 3);	/* untouched */
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 10, 0, out) != ELK_OK);

	/* FIFO */
	ASSERT_EQ(elk_modbus_device_add_fifo(ts_ctx, "host", &(elk_modbus_fifo_t){ .address = 7, .count = 0, .values = NULL }), ELK_OK);	/* empty queue */
	ASSERT_EQ(elk_device_set_fifo(ts_ctx, "host", 7, 3, in), ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_fifo(ts_ctx, "host", &(elk_modbus_fifo_t){ .address = 7, .count = 1, .values = in }) != ELK_OK);	/* duplicate */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "already defined") != NULL);
	ASSERT_EQ(elk_device_set_fifo(ts_ctx, "host", 8, 1, in) != ELK_OK);
	ASSERT_EQ(elk_device_set_fifo(ts_ctx, "host", 7, 32, in) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_fifo(ts_ctx, "host", &(elk_modbus_fifo_t){ .address = 9, .count = 32, .values = in }) != ELK_OK);
	ASSERT_EQ(elk_device_set_fifo(ts_ctx, "host", 7, 0, NULL), ELK_OK);

	/* CANopen */
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &(elk_modbus_canopen_object_t){ .node = 5, .index = 0x6041, .subindex = 1, .size = 4, .data = bin }), ELK_OK);
	ASSERT_EQ(elk_device_read_canopen(ts_ctx, "host", 5, 0x6041, 1, 1, 2, bout) == ELK_OK && bout[0] == 8 && bout[1] == 7);
	ASSERT_EQ(elk_device_write_canopen(ts_ctx, "host", 5, 0x6041, 1, 2, 2, bin), ELK_OK);
	ASSERT_EQ(elk_device_read_canopen(ts_ctx, "host", 5, 0x6041, 1, 0, 4, bout), ELK_OK);
	ASSERT_EQ(bout[0] == 9 && bout[1] == 8 && bout[2] == 9 && bout[3] == 8);
	ASSERT_EQ(elk_device_write_canopen(ts_ctx, "host", 5, 0x6041, 1, 3, 2, bin) != ELK_OK);	/* past the length */
	ASSERT_EQ(elk_device_read_canopen(ts_ctx, "host", 5, 0x6041, 1, 0, 5, bout) != ELK_OK);
	ASSERT_EQ(elk_device_read_canopen(ts_ctx, "host", 5, 0x6041, 2, 0, 1, bout) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &(elk_modbus_canopen_object_t){ .node = 5, .index = 0x6041, .subindex = 1, .size = 4, .data = bin }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &(elk_modbus_canopen_object_t){ .node = 0, .index = 0x6041, .subindex = 2, .size = 4, .data = bin }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &(elk_modbus_canopen_object_t){ .node = 128, .index = 0x6041, .subindex = 2, .size = 4, .data = bin }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &(elk_modbus_canopen_object_t){ .node = 5, .index = 0x6041, .subindex = 2, .size = 0, .data = bin }) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &(elk_modbus_canopen_object_t){ .node = 5, .index = 0x6041, .subindex = 2, .size = 239, .data = bin }) != ELK_OK);
}

TEST(ApiRemoveFileRecordFifoAndCanopenObject)
{
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "host", .ids = { ELK_MODBUS_UNIT(1) } });
	uint16_t	in[3]  = { 1, 2, 3 };
	uint16_t	out[3] = { 0 };
	uint8_t		bin[4] = { 9, 8, 7, 6 };
	uint8_t		bout[4] = { 0 };
	elk_modbus_file_record_t	first  = { .file = 3, .record = 10, .count = 3, .values = in };
	elk_modbus_file_record_t	second = { .file = 3, .record = 20, .count = 3, .values = in };
	elk_modbus_fifo_t		fifo   = { .address = 7 };
	elk_modbus_canopen_object_t	object = { .node = 5, .index = 0x6041, .subindex = 1, .size = 4, .data = bin };

	/* A range goes by its first record; the others stay; the file goes with the last one. */
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &first), ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &second), ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_file_record(ts_ctx, "host", &first), ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 10, 1, out) != ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 20, 3, out), ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_file_record(ts_ctx, "host", &first) != ELK_OK);	/* already gone */
	ASSERT_EQ(elk_modbus_device_remove_file_record(ts_ctx, "host", &(elk_modbus_file_record_t){ .file = 3, .record = 21 }) != ELK_OK);	/* not a first record */
	ASSERT_EQ(elk_modbus_device_remove_file_record(ts_ctx, "host", &second), ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ts_ctx, "host", 3, 20, 1, out) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_file_record(ts_ctx, "host", &first), ELK_OK);	/* the range is free again */
	ASSERT_EQ(elk_modbus_device_remove_file_record(ts_ctx, "host", NULL) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_file_record(ts_ctx, "nope", &first) != ELK_OK);

	/* FIFO */
	ASSERT_EQ(elk_modbus_device_add_fifo(ts_ctx, "host", &fifo), ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_fifo(ts_ctx, "host", &fifo), ELK_OK);
	ASSERT_EQ(elk_device_set_fifo(ts_ctx, "host", 7, 1, in) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_fifo(ts_ctx, "host", &fifo) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_fifo(ts_ctx, "host", &fifo), ELK_OK);

	/* CANopen */
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &object), ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_canopen_object(ts_ctx, "host", &object), ELK_OK);
	ASSERT_EQ(elk_device_read_canopen(ts_ctx, "host", 5, 0x6041, 1, 0, 4, bout) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_remove_canopen_object(ts_ctx, "host", &object) != ELK_OK);
	ASSERT_EQ(elk_modbus_device_add_canopen_object(ts_ctx, "host", &object), ELK_OK);
}

TEST(ApiAccessHookFileRecordReadRunsPerSubRequestAndRefreshes)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	target_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_READ_FILE_RECORD, 14,
			  6, 0, 1, 0, 1, 0, 2,		/* file 1, records 1-2 */
			  6, 0, 2, 0, 5, 0, 1 };	/* file 2, record 5 */

	target_log.refresh = true;
	ASSERT_EQ(hook_pdu(ctx, "targets", req, sizeof(req), resp), 2 + 5 + 3 + 2);
	ASSERT_EQ(target_log.calls, 2);
	ASSERT_EQ(target_log.seen[0].target == ELK_TARGET_FILE_RECORD &&
		  target_log.seen[0].kind == ELK_ACCESS_READ &&
		  target_log.seen[0].payload.file_record.file == 1 &&
		  target_log.seen[0].payload.file_record.record == 1 &&
		  target_log.seen[0].payload.file_record.count == 2 &&
		  target_log.seen[0].payload.file_record.values == NULL &&
		  target_log.seen[0].function_code == FC_READ_FILE_RECORD);
	ASSERT_EQ(target_log.seen[1].payload.file_record.file == 2 && target_log.seen[1].payload.file_record.record == 5 && target_log.seen[1].payload.file_record.count == 1);
	/* the hook rewrote record 1 and record 5 before the response was built */
	ASSERT_EQ(resp[0] == FC_READ_FILE_RECORD && resp[1] == 10);
	ASSERT_EQ(resp[2] == 5 && resp[3] == 6 && resp[4] == 0 && resp[5] == 99 && resp[6] == 0 && resp[7] == 30);
	ASSERT_EQ(resp[8] == 3 && resp[9] == 6 && resp[10] == 0 && resp[11] == 99);

	/* a veto on the second sub-request answers that exception */
	memset(&target_log, 0, sizeof(target_log));
	target_log.veto_call = 2;
	target_log.answer    = 6;
	ASSERT_EQ(hook_pdu(ctx, "targets", req, sizeof(req), resp) == 2 && resp[0] == (FC_READ_FILE_RECORD | 0x80) && resp[1] == 6);
	ASSERT_EQ(target_log.calls, 2);
}

TEST(ApiAccessHookFileRecordSkippedForInvalidRequests)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	target_device(&ctx);
	u8		resp[260];
	u8		bad_record[] = { FC_READ_FILE_RECORD, 14,
				 6, 0, 1, 0, 1, 0, 1,
				 6, 0, 1, 0, 3, 0, 1 };	/* file 1 has no record 3 */
	u8		bad_shape[] = { FC_READ_FILE_RECORD, 7, 5, 0, 1, 0, 0, 0, 1 };
	u8		bad_write[] = { FC_WRITE_FILE_RECORD, 18,
				6, 0, 1, 0, 0, 0, 1, 0, 7,
				6, 0, 1, 0, 3, 0, 1, 0, 8 };

	ASSERT_EQ(hook_pdu(ctx, "targets", bad_record, sizeof(bad_record), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(hook_pdu(ctx, "targets", bad_shape, sizeof(bad_shape), resp) == 2 && resp[1] == 3);
	ASSERT_EQ(hook_pdu(ctx, "targets", bad_write, sizeof(bad_write), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(target_log.calls, 0);
}

TEST(ApiAccessHookFileRecordWriteVetoWritesNothing)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	target_device(&ctx);
	u8		resp[260];
	u8		req[] = { FC_WRITE_FILE_RECORD, 18,
			  6, 0, 1, 0, 0, 0, 1, 0, 77,		/* file 1, record 0 = 77 */
			  6, 0, 1, 0, 1, 0, 1, 0, 88 };	/* file 1, record 1 = 88 */
	uint16_t	out[3];

	target_log.veto_call = 2;
	target_log.answer    = 4;
	ASSERT_EQ(hook_pdu(ctx, "targets", req, sizeof(req), resp) == 2 && resp[0] == (FC_WRITE_FILE_RECORD | 0x80) && resp[1] == 4);
	ASSERT_EQ(target_log.calls, 2);
	ASSERT_EQ(target_log.seen[0].kind == ELK_ACCESS_WRITE &&
		  target_log.seen[0].target == ELK_TARGET_FILE_RECORD &&
		  target_log.seen[0].payload.file_record.file == 1 &&
		  target_log.seen[0].payload.file_record.record == 0 &&
		  target_log.seen[0].payload.file_record.count == 1 &&
		  target_log.values[0][0] == 77);
	ASSERT_EQ(target_log.values[1][0] == 88 && target_log.seen[1].payload.file_record.record == 1);
	ASSERT_EQ(elk_device_read_file_records(ctx, "targets", 1, 0, 3, out), ELK_OK);
	ASSERT_EQ(out[0] == 10 && out[1] == 20 && out[2] == 30);

	memset(&target_log, 0, sizeof(target_log));
	ASSERT_EQ(hook_pdu(ctx, "targets", req, sizeof(req), resp) == sizeof(req) && memcmp(resp, req, sizeof(req)) == 0);
	ASSERT_EQ(target_log.calls, 2);
	ASSERT_EQ(elk_device_read_file_records(ctx, "targets", 1, 0, 3, out), ELK_OK);
	ASSERT_EQ(out[0] == 77 && out[1] == 88 && out[2] == 30);
}

TEST(ApiAccessHookFifoRefreshesBeforeTheRead)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	target_device(&ctx);
	u8		resp[260];
	u8		req[]     = { FC_READ_FIFO_QUEUE, 0x01, 0x00 };
	u8		missing[] = { FC_READ_FIFO_QUEUE, 0x02, 0x00 };

	ASSERT_EQ(hook_pdu(ctx, "targets", missing, sizeof(missing), resp) == 2 && resp[1] == 2);
	ASSERT_EQ(target_log.calls, 0);

	target_log.refresh = true;
	ASSERT_EQ(hook_pdu(ctx, "targets", req, sizeof(req), resp), 5 + 4);
	ASSERT_EQ(target_log.calls == 1 &&
		  target_log.seen[0].target == ELK_TARGET_FIFO &&
		  target_log.seen[0].kind == ELK_ACCESS_READ &&
		  target_log.seen[0].payload.fifo.address == 0x0100 &&
		  target_log.seen[0].function_code == FC_READ_FIFO_QUEUE);
	ASSERT_EQ(resp[3] == 0 && resp[4] == 2 && resp[6] == 7 && resp[8] == 8);

	memset(&target_log, 0, sizeof(target_log));
	target_log.veto_call = 1;
	target_log.answer    = 6;
	ASSERT_EQ(hook_pdu(ctx, "targets", req, sizeof(req), resp) == 2 && resp[0] == (FC_READ_FIFO_QUEUE | 0x80) && resp[1] == 6);
}

TEST(ApiAccessHookCanopenReadRefreshesAndWriteVetoUsesAbortCode)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	target_device(&ctx);
	u8		resp[260];
	u8		read[]  = { FC_ENCAPSULATED_INTERFACE_TRANSPORT, 0x0D, 0x00, 0x00, 5, 0x60, 0x41, 0,
				    0, 0, 0, 4 };
	u8		write[] = { FC_ENCAPSULATED_INTERFACE_TRANSPORT, 0x0D, 0x01, 0x00, 5, 0x60, 0x41, 0,
				    0, 1, 0, 2, 0x11, 0x22 };
	u8		missing[] = { FC_ENCAPSULATED_INTERFACE_TRANSPORT, 0x0D, 0x00, 0x00, 5, 0x60, 0x42, 0,
				      0, 0, 0, 1 };
	u8		out[4];

	ASSERT_EQ(hook_pdu(ctx, "targets", missing, sizeof(missing), resp) == 10 && resp[6] == 0x0B);
	ASSERT_EQ(target_log.calls, 0);

	target_log.refresh = true;
	ASSERT_EQ(hook_pdu(ctx, "targets", read, sizeof(read), resp), 12 + 4);
	ASSERT_EQ(target_log.calls == 1 &&
		  target_log.seen[0].target == ELK_TARGET_CANOPEN &&
		  target_log.seen[0].kind == ELK_ACCESS_READ &&
		  target_log.seen[0].payload.canopen.node == 5 &&
		  target_log.seen[0].payload.canopen.index == 0x6041 &&
		  target_log.seen[0].payload.canopen.subindex == 0 &&
		  target_log.seen[0].payload.canopen.offset == 0 &&
		  target_log.seen[0].payload.canopen.count == 4 &&
		  target_log.seen[0].payload.canopen.data == NULL &&
		  target_log.seen[0].function_code == FC_ENCAPSULATED_INTERFACE_TRANSPORT);
	ASSERT_EQ(resp[12] == 0xAB && resp[13] == 0xCD && resp[14] == 3 && resp[15] == 4);

	memset(&target_log, 0, sizeof(target_log));
	target_log.veto_call = 1;
	target_log.answer    = 6;
	ASSERT_EQ(hook_pdu(ctx, "targets", write, sizeof(write), resp), 10);
	{
		const u8 want[] = { 0xAB, 0xFF, 0x00, 0x06, 0x0D, 0xCE, 0x20, 0x00, 0x00, 0x08 };

		ASSERT_EQ(resp, want, sizeof(want));
	}
	ASSERT_EQ(target_log.seen[0].kind == ELK_ACCESS_WRITE &&
		  target_log.seen[0].payload.canopen.offset == 1 &&
		  target_log.seen[0].payload.canopen.count == 2 &&
		  target_log.seen[0].payload.canopen.data_size == 2 &&
		  target_log.data[0][0] == 0x11 &&
		  target_log.data[0][1] == 0x22);
	ASSERT_EQ(elk_device_read_canopen(ctx, "targets", 5, 0x6041, 0, 0, 4, out), ELK_OK);
	ASSERT_EQ(out[0] == 0xAB && out[1] == 0xCD && out[2] == 3 && out[3] == 4);	/* the read refresh, not the vetoed write */

	memset(&target_log, 0, sizeof(target_log));
	ASSERT_EQ(hook_pdu(ctx, "targets", write, sizeof(write), resp), 12);
	ASSERT_EQ(elk_device_read_canopen(ctx, "targets", 5, 0x6041, 0, 0, 4, out), ELK_OK);
	ASSERT_EQ(out[0] == 0xAB && out[1] == 0x11 && out[2] == 0x22 && out[3] == 4);
}

TEST(ApiHostCallsNeverRunTheTargetHook)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	target_device(&ctx);
	uint16_t	word = 1;
	uint8_t		byte = 1;

	ASSERT_EQ(elk_device_write_file_records(ctx, "targets", 1, 0, 1, &word), ELK_OK);
	ASSERT_EQ(elk_device_read_file_records(ctx, "targets", 1, 0, 1, &word), ELK_OK);
	ASSERT_EQ(elk_device_set_fifo(ctx, "targets", 0x0100, 1, &word), ELK_OK);
	ASSERT_EQ(elk_device_write_canopen(ctx, "targets", 5, 0x6041, 0, 0, 1, &byte), ELK_OK);
	ASSERT_EQ(elk_device_read_canopen(ctx, "targets", 5, 0x6041, 0, 0, 1, &byte), ELK_OK);
	ASSERT_EQ(target_log.calls, 0);
}

/* ---- Programmable user-defined function codes ---- */

static struct function_log
{
	int		calls;
	uint8_t		unit;
	uint8_t		code;
	size_t		len;
	uint8_t		data[8];
	int		result;
	size_t		reply_size;
} fn_log;

/* Replies with the request data reversed, plus a live holding value; the first data byte picks
 * the other outcomes. */
static void
station_fn(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	const uint8_t*	data = call->payload.modbus.data;
	size_t		len  = call->payload.modbus.size;
	double		v    = 0;

	fn_log.calls++;
	fn_log.unit = call->payload.modbus.unit_id;
	fn_log.code = call->payload.modbus.function_code;
	fn_log.len  = len;
	memcpy(fn_log.data, data, len < sizeof(fn_log.data) ? len : sizeof(fn_log.data));
	if (user)
		(*(int*)user)++;
	if (len > 0 && data[0] == 0xE0)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION;
		reply->modbus_exception = data[1];
		return;
	}
	if (len > 0 && data[0] == 0xE1)
	{
		reply->kind = ELK_REPLY_NONE;
		return;
	}
	if (len > 0 && data[0] == 0xE2)
	{
		memset(reply->data, 0xAB, reply->capacity);
		reply->size = reply->capacity;
		return;
	}
	if (len > 0 && data[0] == 0xE3)
	{
		reply->size = reply->capacity + 1;
		return;
	}
	if (len > 0 && data[0] == 0xE4)
	{
		reply->kind = (elk_reply_kind_t)99;
		return;
	}
	if (len > 0 && data[0] == 0xE5)
	{
		reply->kind = ELK_REPLY_MODBUS_EXCEPTION;	/* code 0 is not an exception */
		return;
	}
	(void)ts_get_number(ctx, device, ELK_MODBUS_HOLDING, 0, &v);
	for (size_t i = 0; i < len; i++)
		reply->data[i] = data[len - 1 - i];
	reply->data[len] = (uint8_t)v;
	reply->size       = len + 1;
}

static void
function_device(elk_t** ctx, int* user)
{
	elk_point_t	p = holding(0, 7);

	elk_create(ctx);
	elk_add_device(*ctx, &(elk_device_t){ .name = "fn", .ids = { ELK_MODBUS_UNIT(1) } });
	(void)elk_device_add_point(*ctx, "fn", &p);
	memset(&fn_log, 0, sizeof(fn_log));
	ASSERT_EQ(elk_device_add_function(*ctx, "fn", &(elk_function_t){ .name = "station", .id.modbus = 0x41,
								     .fn = station_fn, .user = user }), ELK_OK);
}

TEST(ApiFunctionAnswersWithTheCallbackReply)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	int		count = 0;
	function_device(&ctx, &count);
	device_t* dev = find_device_named(ctx, "fn");
	u8		resp[MODBUS_MAX_PDU];
	const u8	req[] = { 0x41, 1, 2, 3 };
	elk_device_info_t info;

	ASSERT_EQ(hook_pdu(ctx, "fn", req, sizeof(req), resp), 5);
	ASSERT_EQ(resp[0] == 0x41 && resp[1] == 3 && resp[2] == 2 && resp[3] == 1 && resp[4] == 7);
	ASSERT_EQ(count == 1 && fn_log.code == 0x41 && fn_log.len == 3 && fn_log.data[0] == 1);
	ts_set_number(ctx, "fn", ELK_MODBUS_HOLDING, 0, 9);
	ASSERT_EQ(hook_pdu(ctx, "fn", req, sizeof(req), resp) == 5 && resp[4] == 9);
	ASSERT_EQ(elk_device_info(ctx, "fn", &info), ELK_OK);
	ASSERT_EQ(info.function_count == 1 && info.functions[0].id.modbus == 0x41 &&
		  strcmp(info.functions[0].name, "station") == 0);
	ASSERT_EQ(dev->message_count == 2 && dev->com_event_count == 2);
}

TEST(ApiFunctionExceptionNoResponseAndBrokenCallbacks)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	function_device(&ctx, NULL);
	device_t* dev = find_device_named(ctx, "fn");
	u8		resp[MODBUS_MAX_PDU];
	const u8	exc[]   = { 0x41, 0xE0, 6 };
	const u8	silent[] = { 0x41, 0xE1 };
	const u8	full[]  = { 0x41, 0xE2 };
	const u8	over[]  = { 0x41, 0xE3 };
	const u8	bad[]   = { 0x41, 0xE4 };
	const u8	zero[]  = { 0x41, 0xE5 };
	const u8	empty[] = { 0x41 };

	ASSERT_EQ(hook_pdu(ctx, "fn", exc, sizeof(exc), resp), 2);
	ASSERT_EQ(resp[0] == 0xC1 && resp[1] == 6);
	ASSERT_EQ(dev->diag_exception_count, 1);
	ASSERT_EQ(hook_pdu(ctx, "fn", silent, sizeof(silent), resp), 0);
	ASSERT_EQ(hook_pdu(ctx, "fn", full, sizeof(full), resp), MODBUS_MAX_PDU);
	ASSERT_EQ(resp[0] == 0x41 && resp[1] == 0xAB && resp[252] == 0xAB);
	ASSERT_EQ(hook_pdu(ctx, "fn", over, sizeof(over), resp), 2);	/* too long: exception 04 */
	ASSERT_EQ(resp[0] == 0xC1 && resp[1] == 4);
	ASSERT_EQ(hook_pdu(ctx, "fn", bad, sizeof(bad), resp), 2);	/* unknown reply kind */
	ASSERT_EQ(resp[0] == 0xC1 && resp[1] == 4);
	ASSERT_EQ(hook_pdu(ctx, "fn", zero, sizeof(zero), resp), 2);	/* exception code 0 */
	ASSERT_EQ(resp[0] == 0xC1 && resp[1] == 4);
	ASSERT_EQ(hook_pdu(ctx, "fn", empty, sizeof(empty), resp), 2);
	ASSERT_EQ(resp[0] == 0x41 && resp[1] == 7 && fn_log.len == 0);
}

static void
noop_fn(void* user, elk_t* ctx, const char* device, const elk_call_t* call, elk_reply_t* reply)
{
	(void)user; (void)ctx; (void)device; (void)call; (void)reply;
}

TEST(ApiRemoveFunction)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	function_device(&ctx, NULL);

	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 0x42, .fn = noop_fn }), ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "b", .id.modbus = 0x43, .fn = noop_fn }), ELK_OK);
	ASSERT_EQ(elk_device_remove_function(ctx, "fn", "a"), ELK_OK);
	ASSERT_EQ(elk_device_remove_function(ctx, "fn", "a") != ELK_OK);	/* already gone */
	ASSERT_EQ(elk_device_remove_function(ctx, "fn", NULL) != ELK_OK);
	ASSERT_EQ(elk_device_remove_function(ctx, "nope", "b") != ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 0x42, .fn = noop_fn }), ELK_OK);	/* name and code are free */
	ASSERT_EQ(elk_device_remove_function(ctx, "fn", "b"), ELK_OK);
}

TEST(ApiFunctionRejectsBuiltinDuplicatesAndTheLimit)
{
	elk_t*	ctx = NULL;
	DEFER(ts_defer_destroy, &ctx);
	function_device(&ctx, NULL);
	char	name[8];

	ASSERT_EQ(elk_device_add_function(ctx, NULL, &(elk_function_t){ .name = "a", .id.modbus = 0x42, .fn = noop_fn }) != ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", NULL) != ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 0x42 }) != ELK_OK);	/* no callback */
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .fn = noop_fn }) != ELK_OK);	/* no id */
	ASSERT(strstr(elk_last_error(ctx), "id.modbus") != NULL);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .id.modbus = 0x42, .fn = noop_fn }) != ELK_OK);	/* no name */
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "Bad Name", .id.modbus = 0x42, .fn = noop_fn }) != ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 128, .fn = noop_fn }) != ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 0x03, .fn = noop_fn }) != ELK_OK);	/* built in */
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 0x2B, .fn = noop_fn }) != ELK_OK);
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "a", .id.modbus = 0x41, .fn = noop_fn }) != ELK_OK);	/* duplicate code */
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "station", .id.modbus = 0x42, .fn = noop_fn }) != ELK_OK);	/* duplicate name */
	for (uint8_t c = 0x42; c <= 0x48; c++)
	{
		snprintf(name, sizeof(name), "f%u", c);
		ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = name, .id.modbus = c, .fn = noop_fn }), ELK_OK);
	}
	ASSERT_EQ(elk_device_add_function(ctx, "fn", &(elk_function_t){ .name = "ninth", .id.modbus = 0x49, .fn = noop_fn }) != ELK_OK);
}

#if WITH_CONFIG
TEST(ApiFunctionConflictsWithConfigAndSharesFaultsAndListenOnly)
{
	char		path[] = "/tmp/elk-api-XXXXXX";
	elk_device_info_t info;
	u8		resp[MODBUS_MAX_PDU];
	const u8	req[] = { 0x41, 5 };
	const u8	cfg[] = { 0x42, 1 };
	fault_decision_t decision;
	rng_t		rng;

	ASSERT_EQ(write_config(path,
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 7)) (function \"cfg\" (id (modbus 66)) (on (modbus \"01\") (reply \"AA\"))) (fault (kind error) (code 6) (percent 100)))\n"));
	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_FILE, path, NULL), ELK_OK);
	device_t*	dev = find_device_named(ts_ctx, "dev-1");
	ASSERT_EQ(elk_device_add_function(ts_ctx, "dev-1", &(elk_function_t){ .name = "other", .id.modbus = 66, .fn = noop_fn }) != ELK_OK);	/* code defined by config */
	ASSERT_EQ(elk_device_add_function(ts_ctx, "dev-1", &(elk_function_t){ .name = "cfg", .id.modbus = 67, .fn = noop_fn }) != ELK_OK);	/* name defined by config */
	ASSERT_EQ(elk_device_add_function(ts_ctx, "dev-1", &(elk_function_t){ .name = "station", .id.modbus = 0x41, .fn = station_fn }), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "dev-1", &info) == ELK_OK && info.function_count == 2);
	ASSERT_EQ(info.functions[0].id.modbus == 66 && strcmp(info.functions[0].name, "cfg") == 0);
	ASSERT_EQ(info.functions[1].id.modbus == 0x41 && strcmp(info.functions[1].name, "station") == 0);
	rng_seed(&rng, 1);
	ASSERT_EQ(modbus_handle_request(dev, &rng, 0, req, sizeof(req), resp, &decision) > 0);
	ASSERT_EQ(decision.exception_code, 6);	/* the fault still replaces the answer */
	ASSERT_EQ(modbus_handle_request(dev, &rng, 0, cfg, sizeof(cfg), resp, &decision),
		  2);
	ASSERT_EQ(decision.exception_code, 6);
	/* listen-only: no call, no response */
	{
		const u8 listen[] = { 0x08, 0x00, 0x04, 0x00, 0x00 };
		int	 before   = fn_log.calls;

		ASSERT_EQ(modbus_handle_pdu(dev, 0, listen, sizeof(listen), resp), 0);
		ASSERT_EQ(modbus_handle_pdu(dev, 0, req, sizeof(req), resp), 0);
		ASSERT_EQ(fn_log.calls, before);
	}
}
#endif

/* ---- Frame hook ---- */

enum frame_action_t
{
	FRAME_PASS,
	FRAME_EDIT,	/* decode the PDU, set pdu[edit_index] = edit_value, encode again */
	FRAME_DROP,
	FRAME_TOO_LONG,
	FRAME_BAD_CHECKSUM,
};

static struct frame_log_t
{
	unsigned		calls;
	elk_frame_direction_t dir[8];
	transport_t		transport;
	const char*	endpoint;
	char			peer[64];
	size_t			len[8];
	size_t			capacity;
	struct frame_rule_t
	{
		enum frame_action_t	action;
		unsigned		edit_index;
		uint8_t			edit_value;
	} rule[2];	/* by direction */
	unsigned		long_warnings;
} frame_log;

static void
frame_warn_sink(void* user, elk_log_level_t level, const char* message)
{
	(void)user;
	if (level == ELK_LOG_WARN && strstr(message, "frame hook returned"))
		frame_log.long_warnings++;
}

/* Rewrites the PDU of a frame in any framing and encodes the frame again. */
static size_t
frame_edit_pdu(elk_frame_t* f, unsigned index, uint8_t value)
{
	u8		pdu[MODBUS_MAX_PDU];
	u8		decoded[MODBUS_MAX_PDU + 2];
	u8		addr = 0;
	const u8*	in = NULL;
	u32		n = 0;

	switch (f->framing)
	{
	case ELK_FRAMING_MODBUS_MBAP:
		f->data[7 + index] = value;
		return f->size;
	case ELK_FRAMING_MODBUS_RTU:
		if (!modbus_rtu_decode(f->data, (u32)f->size, &addr, &in, &n))
			return 0;
		memcpy(pdu, in, n);
		pdu[index] = value;
		return modbus_rtu_encode(f->data, addr, pdu, n);
	default:
		if (!modbus_ascii_decode(f->data, (u32)f->size, decoded, &addr, &in, &n))
			return 0;
		memcpy(pdu, in, n);
		pdu[index] = value;
		return modbus_ascii_encode(f->data, addr, pdu, n);
	}
}

static size_t
frame_hook(void* user, elk_t* ctx, const char* endpoint, elk_frame_t* f)
{
	(void)ctx;
	const struct frame_rule_t* rule = &frame_log.rule[f->direction];

	(void)user;
	if (frame_log.calls < 8)
	{
		frame_log.dir[frame_log.calls] = f->direction;
		frame_log.len[frame_log.calls] = f->size;
	}
	frame_log.calls++;
	frame_log.transport = transport_of(f->link, f->framing);
	frame_log.endpoint   = endpoint;
	frame_log.capacity = f->capacity;
	snprintf(frame_log.peer, sizeof(frame_log.peer), "%s", f->peer);
	switch (rule->action)
	{
	case FRAME_EDIT:
		return frame_edit_pdu(f, rule->edit_index, rule->edit_value);
	case FRAME_DROP:
		return 0;
	case FRAME_TOO_LONG:
		return f->capacity + 1;
	case FRAME_BAD_CHECKSUM:
		if (f->framing == ELK_FRAMING_MODBUS_ASCII)
			f->data[f->size - 4] = f->data[f->size - 4] == '0' ? '1' : '0';
		else
			f->data[f->size - 1] ^= 0xFF;
		return f->size;
	default:
		return f->size;
	}
}

/* Sends the read of holding register 0 of unit 1 in the framing of the mode. */
static bool
frame_send(transport_t mode, int fd)
{
	switch (mode)
	{
	case XPORT_TCP:
	case XPORT_UDP:
		return ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING));
	case XPORT_RTU_TCP:
	case XPORT_RTU_UDP:
	case XPORT_RTU_FD:
		return ts_rtu_send(fd, 1, READ_HOLDING, sizeof(READ_HOLDING), true);
	default:
		return ts_ascii_send(fd, 1, READ_HOLDING, sizeof(READ_HOLDING), true);
	}
}

/* Sends the request, steps the endpoint and returns the register value of the answer, or -1. */
static int
frame_roundtrip(elk_t* ctx, transport_t mode, int fd)
{
	u8		raw[MODBUS_ASCII_MAX_FRAME];
	u8		decoded[MODBUS_MAX_PDU + 2];
	u8		pdu[MODBUS_MAX_PDU];
	u8		addr = 0;
	const u8*	in = pdu;
	u32		n = 0;
	s32		got = 0;
	bool		ok = frame_send(mode, fd) && pump(ctx, fd);

	if (!ok)
		return -1;
	switch (mode)
	{
	case XPORT_TCP:
		ok = ts_mbap_recv(fd, 1, 7, pdu, &n, 1000);
		break;
	case XPORT_UDP:
		ok = ts_udp_mbap_recv(fd, 1, 7, pdu, &n, 1000);
		break;
	case XPORT_RTU_TCP:
	case XPORT_RTU_FD:
		ok = ts_rtu_recv(fd, &addr, pdu, &n, 1000, true);
		break;
	case XPORT_ASCII_TCP:
	case XPORT_ASCII_FD:
		ok = ts_ascii_recv_response(fd, &addr, pdu, &n, 1000, true);
		break;
	default:
		got = ts_udp_recv(fd, raw, sizeof(raw), 1000);
		ok = got > 0;
		if (ok && mode == XPORT_RTU_UDP)
			ok = modbus_rtu_decode(raw, (u32)got, &addr, &in, &n);
		else if (ok)
			ok = modbus_ascii_decode(raw, (u32)got, decoded, &addr, &in, &n);
		break;
	}
	if (!ok || n != 4)
		return -1;
	return (in[2] << 8) | in[3];
}

/* Steps the endpoint for a while and reports whether the peer got nothing. */
static bool
frame_silent(elk_t* ctx, int fd)
{
	u64 until = os_now_ms() + 150;

	while (os_now_ms() < until)
		(void)elk_step(ctx, 1);
	return ts_no_data(fd, 50);
}

TEST(ApiFrameHookSeesRewritesAndDropsFramesOnEveryTransport)
{
	static const struct
	{
		transport_t	transport;
		const char*	name;
		bool		datagram;
		bool		fd;
		size_t		capacity;
		size_t		req_len;
		size_t		resp_len;
	} modes[] = {
		{ XPORT_TCP,       "tcp",       false, false, 260, 12, 11 },
		{ XPORT_UDP,       "udp",       true,  false, 260, 12, 11 },
		{ XPORT_RTU_TCP,   "rtu-tcp",   false, false, 256, 8,  7 },
		{ XPORT_RTU_UDP,   "rtu-udp",   true,  false, 256, 8,  7 },
		{ XPORT_RTU_FD,    "rtu-fd",    false, true,  256, 8,  7 },
		{ XPORT_ASCII_TCP, "ascii-tcp", false, false, 513, 17, 15 },
		{ XPORT_ASCII_UDP, "ascii-udp", true,  false, 513, 17, 15 },
		{ XPORT_ASCII_FD,  "ascii-fd",  false, true,  513, 17, 15 },
	};
	static const struct
	{
		const char*		name;
		struct frame_rule_t	rule[2];
		int			value;		/* answer, or -1 for none */
		unsigned		calls;
		bool			warns;
		bool			checksum;	/* frames with a checksum only */
	} cases[] = {
		{ "pass",        { { .action = FRAME_PASS }, { .action = FRAME_PASS } },                  0x1111, 2, false, false },
		{ "rx-edit",     { { FRAME_EDIT, 2, 1 }, { .action = FRAME_PASS } },            0x2222, 2, false, false },
		{ "tx-edit",     { { .action = FRAME_PASS }, { .action = FRAME_EDIT, 3, 0x99 } },         0x1199, 2, false, false },
		{ "rx-drop",     { { .action = FRAME_DROP }, { .action = FRAME_PASS } },                  -1,     1, false, false },
		{ "tx-drop",     { { .action = FRAME_PASS }, { .action = FRAME_DROP } },                  -1,     2, false, false },
		{ "rx-too-long", { { .action = FRAME_TOO_LONG }, { .action = FRAME_PASS } },              -1,     1, true,  false },
		{ "tx-too-long", { { .action = FRAME_PASS }, { .action = FRAME_TOO_LONG } },              -1,     2, true,  false },
		{ "rx-bad-sum",  { { .action = FRAME_BAD_CHECKSUM }, { .action = FRAME_PASS } },          -1,     1, false, true  },
	};
	char name[64];

	DEFER(reset_log, NULL);
	for (u32 m = 0; m < sizeof(modes) / sizeof(modes[0]); m++)
	{
		for (u32 c = 0; c < sizeof(cases) / sizeof(cases[0]); c++)
		{
			elk_t*	ctx = NULL;
			int		pair[2] = { -1, -1 };
			int		sock = -1;
			elk_point_t	p0 = holding(0, 0x1111);
			elk_point_t	p1 = holding(1, 0x2222);
			elk_endpoint_t o = { 0 };
			const char* endpoint;
			int		fd;
			unsigned	calls;

			if (cases[c].checksum && (modes[m].transport == XPORT_TCP || modes[m].transport == XPORT_UDP))
				continue;
#ifdef _WIN32
			if (modes[m].fd)	/* fd modes do not exist on Windows */
				continue;
#endif
			snprintf(name, sizeof(name), "%s %s", modes[m].name, cases[c].name);
			test_case = name;
			DEFER(ts_defer_close_fd, &pair[0]);
			DEFER(ts_defer_close_fd, &pair[1]);
			DEFER(ts_defer_close_fd, &sock);
			DEFER(ts_defer_destroy, &ctx);
			ASSERT_EQ(elk_create(&ctx), ELK_OK);
			elk_add_device(ctx, &(elk_device_t){ .name = "frames", .ids = { ELK_MODBUS_UNIT(1) } });
			memset(&frame_log, 0, sizeof(frame_log));
			memcpy(frame_log.rule, cases[c].rule, sizeof(frame_log.rule));
			ASSERT_EQ(elk_device_add_point(ctx, "frames", &p0) == ELK_OK &&
				  elk_device_add_point(ctx, "frames", &p1) == ELK_OK);
			ASSERT_EQ(elk_device_add_endpoint(ctx, "frames", "ep"), ELK_OK);
			o.name = "ep";
			ts_endpoint_transport(&o, modes[m].transport);
			o.modbus.frame_gap_ms = 2;
			if (modes[m].fd)
			{
				ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair) == 0);
				o.link.fd.fd = pair[1];
				fd = pair[0];
			}
			else
				o.link.tcp.port = ts_free_port();
			ts_endpoint_create(ctx, &o, &endpoint);
			ASSERT_EQ(endpoint != NULL);
			if (!modes[m].fd)
			{
				sock = modes[m].datagram ? ts_udp_loopback(o.link.tcp.port, AF_INET, 1000) :
							   ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
				fd   = sock;
				ASSERT_EQ(fd >= 0);
			}
			ASSERT_EQ(elk_endpoint_set_frame_hook(NULL, NULL, frame_hook, &frame_log) != ELK_OK);
			ASSERT_EQ(elk_endpoint_set_frame_hook(ctx, endpoint, frame_hook, &frame_log) == ELK_OK);
			elk_set_log_sink(frame_warn_sink, NULL);

			if (cases[c].value >= 0)
				ASSERT_EQ(frame_roundtrip(ctx, modes[m].transport, fd) == cases[c].value);
			else
			{
				ASSERT_EQ(frame_send(modes[m].transport, fd));
				ASSERT_EQ(frame_silent(ctx, fd));
			}
			ASSERT_EQ(frame_log.calls == cases[c].calls);
			ASSERT_EQ(frame_log.dir[0] == ELK_FRAME_RECEIVED);
			ASSERT_EQ(cases[c].calls < 2 || frame_log.dir[1] == ELK_FRAME_SENT);
			ASSERT_EQ(frame_log.transport == modes[m].transport && frame_log.endpoint == endpoint);
			ASSERT_EQ(frame_log.capacity == modes[m].capacity);
			ASSERT_EQ(frame_log.len[0] == modes[m].req_len ||
				  cases[c].rule[0].action == FRAME_TOO_LONG);
			ASSERT_EQ(cases[c].calls < 2 || frame_log.len[1] == modes[m].resp_len);
			if (modes[m].fd)
				ASSERT_EQ(frame_log.peer[0] == 0);
			else
				ASSERT_EQ(strncmp(frame_log.peer, "127.0.0.1:", 10) == 0);
			ASSERT_EQ(frame_log.long_warnings == (cases[c].warns ? 1u : 0u));

			/* The connection and the endpoint are fine afterwards; removing the hook stops the calls. */
			calls = frame_log.calls;
			ASSERT_EQ(elk_endpoint_set_frame_hook(ctx, endpoint, NULL, NULL) == ELK_OK);
			ASSERT_EQ(frame_roundtrip(ctx, modes[m].transport, fd) == 0x1111);
			ASSERT_EQ(frame_log.calls == calls);

			elk_set_log_sink(NULL, NULL);
			elk_remove_endpoint(ctx, endpoint);
		}
	}
	test_case = 0;
}

/* Steps every endpoint of the context until fd is readable. */
static bool
pump_context(elk_t* ctx, int fd)
{
	u64 deadline = os_now_ms() + 2000;

	while (os_now_ms() < deadline)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)elk_step(ctx, 1);
		if (poll(&pfd, 1, 0) > 0)
			return true;
	}
	return false;
}

/* One FC 03 read of holding register 0 over MBAP; returns the value, -1 for no reply and -2
 * (exception code in *exception) for an exception. */
static int
mbap_read(elk_t* ctx, int fd, bool udp, u8 unit, u8* exception)
{
	u8	pdu[MODBUS_MAX_PDU];
	u32	len = 0;
	u16	tid = ts_next_tid();

	if (!ts_mbap_send(fd, unit, tid, READ_HOLDING, sizeof(READ_HOLDING)) ||
	    !pump_context(ctx, fd) ||
	    !(udp ? ts_udp_mbap_recv(fd, unit, tid, pdu, &len, 1000) :
		    ts_mbap_recv(fd, unit, tid, pdu, &len, 1000)))
		return -1;
	if (pdu[0] & 0x80)
	{
		*exception = pdu[1];
		return -2;
	}
	return (pdu[2] << 8) | pdu[3];
}

TEST(ApiServersServeTheirAssignedDevicesTogether)
{
	elk_point_t	p1 = holding(0, 11);
	elk_point_t	p2 = holding(0, 22);
	elk_endpoint_t a = { 0 };
	elk_endpoint_t b = { 0 };
	elk_endpoint_t none = { 0 };
	const char* sa;
	const char* sb;
	u8		exception = 0;
	int		tcp;
	int		udp;

	ASSERT_EQ(ts_ctx != NULL);
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "one", .ids = { ELK_MODBUS_UNIT(1) } });
	elk_add_device(ts_ctx, &(elk_device_t){ .name = "two", .ids = { ELK_MODBUS_UNIT(2) } });
	ASSERT_EQ(elk_device_add_point(ts_ctx, "one", &p1) == ELK_OK && elk_device_add_point(ts_ctx, "two", &p2) == ELK_OK);
	ASSERT_EQ(ts_device_endpoint_at(ts_ctx, "one", 0), NULL);

	/* Bad assignments. */
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "one", ""), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "one", "0123456789012345678901234567890123456789") == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "too long") != NULL);

	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "one", "tcp"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "one", "tcp"), ELK_OK);	/* twice is fine */
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "two", "udp"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "one", "udp"), ELK_OK);	/* served by both */
	ASSERT_EQ(strcmp(ts_device_endpoint_at(ts_ctx, "one", 0), "tcp") == 0 &&
		  strcmp(ts_device_endpoint_at(ts_ctx, "one", 1), "udp") == 0 &&
		  ts_device_endpoint_at(ts_ctx, "one", 2) == NULL);

	/* A second unit 1 may exist, on another endpoint only. */
	{
		elk_add_device(ts_ctx, &(elk_device_t){ .name = "dup", .ids = { ELK_MODBUS_UNIT(1) } });

		ASSERT_EQ(dup != NULL);
		ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dup", "tcp") == ELK_ERR_INVALID &&
			  strstr(elk_last_error(ts_ctx), "unit id 1") != NULL);
		ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "dup", "other"), ELK_OK);
	}

	a.name   = "tcp";
	a.link.tcp.port = ts_free_port();
	b.name   = "udp";
	b.link.kind = ELK_LINK_UDP; b.framing = ELK_FRAMING_MODBUS_MBAP;
	b.link.udp.port = ts_free_port();

	/* An endpoint needs devices that list its id, and every endpoint needs an id. */
	none.name   = "nobody";
	none.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &none, &(const char*){ NULL }) != ELK_OK && strstr(elk_last_error(ts_ctx), "nobody") != NULL);
	none.name = NULL;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &none, &(const char*){ NULL }) == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "the endpoint has no name") != NULL);
	ASSERT_EQ(elk_endpoint_check(ts_ctx, &none) == ELK_ERR_INVALID &&
		  strstr(elk_last_error(ts_ctx), "the endpoint has no name") != NULL);
	none.name = "";
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &none, &(const char*){ NULL }) != ELK_OK);

	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);	/* no endpoint yet: the devices tick */
	ts_endpoint_create(ts_ctx, &a, &sa);
	ts_endpoint_create(ts_ctx, &b, &sb);
	ASSERT_EQ(sa != NULL && sb != NULL);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &a, &(const char*){ NULL }) != ELK_OK && strstr(elk_last_error(ts_ctx), "already exists") != NULL);

	tcp = ts_connect_loopback(a.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &tcp);
	udp = ts_udp_loopback(b.link.udp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &udp);
	ASSERT_EQ(tcp >= 0 && udp >= 0);

	/* One elk_step() serves both transports; unit 1 is on both, unit 2 only on UDP. */
	ASSERT_EQ(mbap_read(ts_ctx, tcp, false, 1, &exception), 11);
	ASSERT_EQ(mbap_read(ts_ctx, udp, true, 1, &exception), 11);
	ASSERT_EQ(mbap_read(ts_ctx, udp, true, 2, &exception), 22);
	ASSERT_EQ(mbap_read(ts_ctx, tcp, false, 2, &exception) == -2 && exception == 0x0B);

	/* The shared device shows a host write on both transports. */
	ASSERT_EQ(ts_set_number(ts_ctx, "one", ELK_MODBUS_HOLDING, 0, 33), ELK_OK);
	ASSERT_EQ(mbap_read(ts_ctx, tcp, false, 1, &exception), 33);
	ASSERT_EQ(mbap_read(ts_ctx, udp, true, 1, &exception), 33);

	/* An endpoint closed on its own leaves the others running; elk_stop() ends the combined step. */
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);
	elk_remove_endpoint(ts_ctx, sb);
	ASSERT_EQ(mbap_read(ts_ctx, tcp, false, 1, &exception), 33);
	elk_stop(ts_ctx);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	ASSERT_EQ(elk_run(ts_ctx), ELK_STOPPED);
}

/* elk_stop() ends the run under way, not the context: a later step or run serves again. */
TEST(ApiContextRunsAgainAfterStop)
{
	elk_point_t		p   = holding(0, 44);
	elk_endpoint_t	o   = { 0 };
	const char*		ep  = NULL;
	u8			exception = 0;
	int			fd;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "tcp"), ELK_OK);

	/* A device-only simulation: the stop is reported once, then the devices tick again. */
	elk_stop(ts_ctx);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);

	/* A stop before the run is not lost: the run returns at once. */
	elk_stop(ts_ctx);
	ASSERT_EQ(elk_run(ts_ctx), ELK_STOPPED);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);

	/* A stopped and closed endpoint gives way to a new one that is served. */
	o.name   = "tcp";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &ep), ELK_OK);
	elk_stop(ts_ctx);
	ASSERT_EQ(elk_run(ts_ctx), ELK_STOPPED);
	elk_remove_endpoint(ts_ctx, ep);
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &ep), ELK_OK);
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(mbap_read(ts_ctx, fd, false, 1, &exception), 44);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);
}

#if WITH_CONFIG
TEST(ApiLoadsSeveralServersFromAConfig)
{
	char		path[] = "/tmp/elk-api-XXXXXX";
	char		text[1024];
	int		cfd = mkstemp(path);
	elk_options_t loaded;
	const char* s0;
	const char* s1;
	u16		tcp_port = ts_free_port();
	u16		udp_port = ts_free_port();
	u8		exception = 0;
	int		tcp;
	int		udp;

	DEFER(ts_defer_close_fd, &cfd);
	DEFER(ts_defer_unlink, path);
	ASSERT_EQ(cfd >= 0 && ts_ctx != NULL);
	snprintf(text, sizeof(text),
		 "(endpoint \"t\" (port %u))\n(endpoint \"u\" (link udp) (port %u))\n(device \"a\" (id (modbus 1)) (endpoints \"t\") (point \"holding-0\" (id (modbus (holding 0))) (static 5)))\n(device \"b\" (id (modbus 1)) (endpoints \"u\") (point \"holding-0\" (id (modbus (holding 0))) (static 6)))\n",
		 tcp_port, udp_port);
	ASSERT_EQ(write(cfd, text, strlen(text)), (ssize_t)strlen(text));

	ASSERT_EQ(ts_load_config(&ts_ctx, ELK_CONFIG_FILE, path, &loaded), ELK_OK);
	ASSERT_EQ(loaded.endpoint_count, 2);
	ASSERT_EQ(strcmp(loaded.endpoints[1].name, "u") == 0 &&
		  loaded.endpoints[1].link.kind == ELK_LINK_UDP && loaded.endpoints[1].framing == ELK_FRAMING_MODBUS_MBAP && loaded.endpoints[1].link.udp.port == udp_port);
	ASSERT_EQ(strcmp(loaded.endpoints[0].name, "t"), 0);
	ASSERT_EQ(ts_endpoint_create_from_config_at(ts_ctx, &loaded, 2, &(const char*){ NULL }), ELK_ERR_INVALID);

	/* The same unit id on different endpoints coexists. */
	ASSERT_EQ(ts_device_count(ts_ctx), 2);

	ts_endpoint_create_from_config(ts_ctx, &loaded, &s0);
	ts_endpoint_create_from_config_at(ts_ctx, &loaded, 1, &s1);
	ASSERT_EQ(s0 != NULL && s1 != NULL);
	tcp = ts_connect_loopback(tcp_port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &tcp);
	udp = ts_udp_loopback(udp_port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &udp);
	ASSERT_EQ(tcp >= 0 && udp >= 0);
	ASSERT_EQ(mbap_read(ts_ctx, tcp, false, 1, &exception), 5);
	ASSERT_EQ(mbap_read(ts_ctx, udp, true, 1, &exception), 6);
}
#endif

static struct conn_log_t
{
	unsigned	n;
	struct conn_event_t
	{
		bool			connected;
		uint64_t		id;
		elk_close_reason_t	reason;
		elk_link_t		link;
		const char*	endpoint;
		char			peer[64];
	} ev[16];
} conn_log;

static void
conn_hook(void* user, elk_t* ctx, const char* endpoint, const elk_connection_t* c)
{
	(void)ctx;
	struct conn_event_t* e = &conn_log.ev[conn_log.n % 16];

	(void)user;
	e->connected = c->connected;
	e->id        = c->id;
	e->reason    = c->reason;
	e->link           = c->link;
	e->endpoint    = endpoint;
	snprintf(e->peer, sizeof(e->peer), "%s", c->peer);
	conn_log.n++;
}

/* Steps the endpoint until the log holds `count` events; returns whether it holds exactly that. */
static bool
conn_wait(elk_t* ctx, unsigned count)
{
	u64 deadline = os_now_ms() + 3000;

	while (conn_log.n < count &&
	       os_now_ms() < deadline)
		(void)elk_step(ctx, 10);
	return conn_log.n == count;
}

static void
conn_steps(elk_t* ctx, u32 ms)
{
	u64 until = os_now_ms() + ms;

	while (os_now_ms() < until)
		(void)elk_step(ctx, 10);
}

static void
conn_local_peer(int fd, char* out, size_t cap)
{
	struct sockaddr_in	sa;
	socklen_t		len = sizeof(sa);

	snprintf(out, cap, "?");
	if (getsockname(fd, (struct sockaddr*)&sa, &len) == 0)
		snprintf(out, cap, "127.0.0.1:%u", (unsigned)ntohs(sa.sin_port));
}

TEST(ApiConnectionHookReportsOpenAndCloseOnTcpTransports)
{
	static const struct { transport_t transport; const char* name; } modes[] = {
		{ XPORT_TCP, "tcp" }, { XPORT_RTU_TCP, "rtu-tcp" }, { XPORT_ASCII_TCP, "ascii-tcp" },
	};

	for (u32 m = 0; m < ARRAY_COUNT(modes); m++)
	{
		elk_t*		ctx = NULL;
		elk_point_t		p0  = holding(0, 0x1111);
		elk_endpoint_t	o   = { 0 };
		const char*	endpoint = NULL;
		char			peer[64];
		char			peer2[64];
		uint64_t		id1;
		int			c1 = -1, c2 = -1, c3 = -1, c4 = -1;

		test_case = modes[m].name;
		memset(&conn_log, 0, sizeof(conn_log));
		DEFER(ts_defer_close_fd, &c1);
		DEFER(ts_defer_close_fd, &c2);
		DEFER(ts_defer_close_fd, &c3);
		DEFER(ts_defer_close_fd, &c4);
		DEFER(ts_defer_destroy, &ctx);
		ASSERT_EQ(elk_create(&ctx) == ELK_OK);
		ASSERT_EQ(elk_add_device(ctx, &(elk_device_t){ .name = "conn", .ids = { ELK_MODBUS_UNIT(1) } }) == ELK_OK && elk_device_add_point(ctx, "conn", &p0) == ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ctx, "conn", "ep"), ELK_OK);
		ts_endpoint_transport(&o, modes[m].transport);
		o.name              = "ep";
		o.link.tcp.port            = ts_free_port();
		o.link.tcp.idle_timeout_ms = 400;
		o.modbus.frame_gap_ms    = 2;
		ASSERT_EQ(ts_endpoint_create(ctx, &o, &endpoint) == ELK_OK);
		ASSERT_EQ(elk_endpoint_set_connection_hook(NULL, NULL, conn_hook, NULL) != ELK_OK);
		ASSERT_EQ(elk_endpoint_set_connection_hook(ctx, endpoint, conn_hook, NULL) == ELK_OK);

		/* Open, then the client leaves. */
		c1 = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
		ASSERT_EQ(c1 >= 0);
		conn_local_peer(c1, peer, sizeof(peer));
		ASSERT_EQ(conn_wait(ctx, 1));
		ASSERT_EQ(conn_log.ev[0].connected && conn_log.ev[0].id != 0 && conn_log.ev[0].reason == ELK_CLOSE_NONE);
		ASSERT_EQ(conn_log.ev[0].link == transport_link(modes[m].transport) && conn_log.ev[0].endpoint == endpoint);
		ASSERT_EQ(strcmp(conn_log.ev[0].peer, peer) == 0);
		id1 = conn_log.ev[0].id;
		ASSERT_EQ(frame_roundtrip(ctx, modes[m].transport, c1) == 0x1111);
		ASSERT_EQ(conn_log.n == 1);
		ts_defer_close_fd(&c1);
		ASSERT_EQ(conn_wait(ctx, 2));
		ASSERT_EQ(!conn_log.ev[1].connected && conn_log.ev[1].id == id1 && conn_log.ev[1].reason == ELK_CLOSE_PEER);
		ASSERT_EQ(strcmp(conn_log.ev[1].peer, peer) == 0);

		/* The slot is reused by the next client: a new id; it idles out. */
		c2 = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
		ASSERT_EQ(c2 >= 0);
		conn_local_peer(c2, peer2, sizeof(peer2));
		ASSERT_EQ(conn_wait(ctx, 3));
		ASSERT_EQ(conn_log.ev[2].connected && conn_log.ev[2].id != id1 && strcmp(conn_log.ev[2].peer, peer2) == 0);
		ASSERT_EQ(conn_wait(ctx, 4));
		ASSERT_EQ(!conn_log.ev[3].connected && conn_log.ev[3].id == conn_log.ev[2].id);
		ASSERT_EQ(conn_log.ev[3].reason == ELK_CLOSE_IDLE_TIMEOUT);
		ts_defer_close_fd(&c2);

		/* A connection made while no hook is installed is never announced, nor is its close. */
		ASSERT_EQ(elk_endpoint_set_connection_hook(ctx, endpoint, NULL, NULL) == ELK_OK);
		c4 = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
		ASSERT_EQ(c4 >= 0);
		conn_steps(ctx, 100);
		ASSERT_EQ(elk_endpoint_set_connection_hook(ctx, endpoint, conn_hook, NULL) == ELK_OK);
		ts_defer_close_fd(&c4);
		conn_steps(ctx, 100);
		ASSERT_EQ(conn_log.n == 4);

		/* Closing the endpoint reports the client that is still connected. */
		c3 = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
		ASSERT_EQ(c3 >= 0);
		ASSERT_EQ(conn_wait(ctx, 5));
		ASSERT_EQ(conn_log.ev[4].connected);
		elk_remove_endpoint(ctx, endpoint);
		ASSERT_EQ(conn_log.n == 6);
		ASSERT_EQ(!conn_log.ev[5].connected && conn_log.ev[5].id == conn_log.ev[4].id);
		ASSERT_EQ(conn_log.ev[5].reason == ELK_CLOSE_ENDPOINT_STOP && conn_log.ev[5].endpoint == endpoint);
		ts_defer_close_fd(&c3);
		ts_defer_destroy(&ctx);
		ASSERT_EQ(conn_log.n == 6);
	}
	test_case = 0;
}

TEST(ApiConnectionHookAcceptsNoConnectionTransportsAndNeverFires)
{
	elk_point_t		p0  = holding(0, 0x1111);
	elk_endpoint_t	o   = { 0 };
	const char*	endpoint = NULL;
	int			fd;

	memset(&conn_log, 0, sizeof(conn_log));
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "udp", .ids = { ELK_MODBUS_UNIT(1) } }) == ELK_OK && elk_device_add_point(ts_ctx, "udp", &p0) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "udp", "ep"), ELK_OK);
	o.link.kind = ELK_LINK_UDP; o.framing = ELK_FRAMING_MODBUS_MBAP;
	o.name = "ep";
	o.link.udp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(elk_endpoint_set_connection_hook(ts_ctx, endpoint, conn_hook, NULL), ELK_OK);
	fd = ts_udp_loopback(o.link.udp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(frame_roundtrip(ts_ctx, XPORT_UDP, fd), 0x1111);
	elk_remove_endpoint(ts_ctx, endpoint);
	ASSERT_EQ(conn_log.n, 0);
	ASSERT_EQ(elk_endpoint_set_connection_hook(ts_ctx, endpoint, conn_hook, NULL) != ELK_OK);	/* closed */
}

#if WITH_CONFIG
TEST(ApiConnectionHookReportsDisconnectFault)
{
	static const struct { transport_t transport; const char* name; } modes[] = {
		{ XPORT_TCP, "tcp" }, { XPORT_RTU_TCP, "rtu-tcp" }, { XPORT_ASCII_TCP, "ascii-tcp" },
	};

	for (u32 m = 0; m < ARRAY_COUNT(modes); m++)
	{
		char			path[] = "/tmp/elk-api-XXXXXX";
		elk_t*		ctx = NULL;
		elk_endpoint_t	o   = { 0 };
		const char*	endpoint = NULL;
		int			fd;

		test_case = modes[m].name;
		memset(&conn_log, 0, sizeof(conn_log));
		ASSERT_EQ(write_config(path, "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 7)) (fault (kind disconnect) (percent 100)))\n"));
		ASSERT_EQ(elk_create(&ctx), ELK_OK);
		DEFER(ts_defer_destroy, &ctx);
		ASSERT_EQ(ts_load_config(&ctx, ELK_CONFIG_FILE, path, NULL), ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(ctx, "dev-1", "ep"), ELK_OK);
		ts_endpoint_transport(&o, modes[m].transport);
		o.name           = "ep";
		o.link.tcp.port         = ts_free_port();
		o.modbus.frame_gap_ms = 2;
		ASSERT_EQ(ts_endpoint_create(ctx, &o, &endpoint) == ELK_OK);
		ASSERT_EQ(elk_endpoint_set_connection_hook(ctx, endpoint, conn_hook, NULL) == ELK_OK);
		fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
		DEFER(ts_defer_close_fd, &fd);
		ASSERT_EQ(fd >= 0);
		ASSERT_EQ(conn_wait(ctx, 1));
		ASSERT_EQ(frame_send(modes[m].transport, fd));
		ASSERT_EQ(conn_wait(ctx, 2));
		ASSERT_EQ(!conn_log.ev[1].connected && conn_log.ev[1].id == conn_log.ev[0].id);
		ASSERT_EQ(conn_log.ev[1].reason == ELK_CLOSE_DISCONNECT_FAULT);
		conn_steps(ctx, 100);
		ASSERT_EQ(conn_log.n == 2);
	}
	test_case = 0;
}
#endif

TEST(ApiConnectionHookReportsErrorForBadMbapHeader)
{
	static const u8		bad[] = { 0, 1, 0, 9, 0, 6, 1, 3, 0, 0, 0, 1 };	/* protocol id 9 */
	elk_point_t		p0  = holding(0, 1);
	elk_endpoint_t	o   = { 0 };
	const char*	endpoint = NULL;
	int			fd;

	memset(&conn_log, 0, sizeof(conn_log));
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "bad", .ids = { ELK_MODBUS_UNIT(1) } }) == ELK_OK && elk_device_add_point(ts_ctx, "bad", &p0) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "bad", "ep"), ELK_OK);
	o.name = "ep";
	o.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(elk_endpoint_set_connection_hook(ts_ctx, endpoint, conn_hook, NULL), ELK_OK);
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(conn_wait(ts_ctx, 1));
	ASSERT_EQ(ts_send_socket(fd, bad, sizeof(bad)));
	ASSERT_EQ(conn_wait(ts_ctx, 2));
	ASSERT_EQ(!conn_log.ev[1].connected && conn_log.ev[1].id == conn_log.ev[0].id);
	ASSERT_EQ(conn_log.ev[1].reason, ELK_CLOSE_ERROR);
}

#if WITH_TLS
TEST(ApiConnectionHookReportsTlsHandshakeFailureAndTimeout)
{
	static const u8		garbage[] = "GET / HTTP/1.1\r\nHost: x\r\n\r\n";
	elk_point_t		p0  = holding(0, 1);
	elk_endpoint_t	o   = { 0 };
	const char*	endpoint = NULL;
	int			fd;

	memset(&conn_log, 0, sizeof(conn_log));
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "tls", .ids = { ELK_MODBUS_UNIT(1) } }) == ELK_OK && elk_device_add_point(ts_ctx, "tls", &p0) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "tls", "ep"), ELK_OK);
	o.link.tcp.port                           = ts_free_port();
	o.name                             = "ep";
	o.link.tcp.tls.enabled                    = true;
	o.link.tcp.tls.certificate                = "tests/tls/server.pem";
	o.link.tcp.tls.private_key                = "tests/tls/server.key";
	o.link.tcp.tls.optional_client_certificate = true;
	o.link.tcp.tls.handshake_timeout_ms       = 200;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	ASSERT_EQ(elk_endpoint_set_connection_hook(ts_ctx, endpoint, conn_hook, NULL), ELK_OK);

	/* Plaintext instead of a ClientHello. */
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(conn_wait(ts_ctx, 1));
	ASSERT_EQ(ts_send_socket(fd, garbage, sizeof(garbage) - 1));
	ASSERT_EQ(conn_wait(ts_ctx, 2));
	ASSERT_EQ(!conn_log.ev[1].connected && conn_log.ev[1].id == conn_log.ev[0].id);
	ASSERT_EQ(conn_log.ev[1].reason, ELK_CLOSE_TLS);

	/* Silence past the handshake timeout. */
	ts_defer_close_fd(&fd);
	fd = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(conn_wait(ts_ctx, 3));
	ASSERT_EQ(conn_wait(ts_ctx, 4));
	ASSERT_EQ(!conn_log.ev[3].connected && conn_log.ev[3].id == conn_log.ev[2].id);
	ASSERT_EQ(conn_log.ev[3].id != conn_log.ev[0].id && conn_log.ev[3].reason == ELK_CLOSE_TLS);
}
#endif

TEST(ApiNamesAreRequiredAndUnique)
{
	elk_point_t	p = holding(0, 1);

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = NULL, .ids = { ELK_MODBUS_UNIT(1) } }), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "device name must be") != NULL);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "one", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "one", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "already used") != NULL);

	p.name = NULL;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "one", &p), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "point name must be") != NULL);
	p.name = "Upper";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "one", &p), ELK_ERR_INVALID);
	p.name = "level";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "one", &p), ELK_OK);
	p.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	p.ids[0].address = 1;
	ASSERT_EQ(elk_device_add_point(ts_ctx, "one", &p), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "another point of the device has this name") != NULL);
	p.name = "pressure";
	ASSERT_EQ(elk_device_add_point(ts_ctx, "one", &p), ELK_OK);
}

TEST(ApiDeviceNamesStayFindableAcrossRemovals)
{
	elk_point_t	p = holding(0, 7);

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "c", .ids = { ELK_MODBUS_UNIT(3) } }), ELK_OK);
	ASSERT_EQ(elk_remove_device(ts_ctx, "a"), ELK_OK);
	/* The devices moved up one place: their names must still be taken, and the removed one is free. */
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(4) } }), ELK_ERR_INVALID);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "c", .ids = { ELK_MODBUS_UNIT(4) } }), ELK_ERR_INVALID);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);

	/* A point is found by name, and a reused device starts without the names of its earlier life. */
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remove_device(ts_ctx, "a"), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "a", &p), ELK_OK);
}

TEST(ApiSetIdsChangesTheUnitIdAndMergeKeepsTheOthers)
{
	elk_device_info_t	info;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1), ELK_MQTT("/a") } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);

	/* Merge: the unit changes and the prefix stays. */
	ASSERT_EQ(elk_set_ids(ts_ctx, "a", NULL, &ELK_MODBUS_UNIT(5), 1, ELK_IDS_MERGE), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "a", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].address, 5);
	ASSERT_EQ(strcmp(info.ids[1].mqtt, "/a"), 0);

	/* Replace: what the list does not name is cleared. */
	ASSERT_EQ(elk_set_ids(ts_ctx, "a", NULL, &ELK_MODBUS_UNIT(6), 1, ELK_IDS_REPLACE), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "a", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].address, 6);
	ASSERT_EQ(info.ids[1].protocol, ELK_PROTOCOL_NONE);
	ASSERT_EQ(elk_set_ids(ts_ctx, "a", NULL, NULL, 0, ELK_IDS_REPLACE), ELK_OK);
	ASSERT_EQ(elk_device_info(ts_ctx, "a", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].protocol, ELK_PROTOCOL_NONE);

	/* Bad input changes nothing. */
	ASSERT_EQ(elk_set_ids(ts_ctx, "nope", NULL, NULL, 0, ELK_IDS_MERGE), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_ids(ts_ctx, "b", NULL, &ELK_MODBUS_UNIT(256), 1, ELK_IDS_MERGE), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_ids(ts_ctx, "b", NULL, &ELK_MQTT("a/+"), 1, ELK_IDS_MERGE), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_ids(ts_ctx, "b", NULL, NULL, 0, (elk_ids_merge_t)7), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_info(ts_ctx, "b", &info), ELK_OK);
	ASSERT_EQ(info.ids[0].address, 2);
}

TEST(ApiSetIdsRefusesAUnitAnEndpointOrASharedEndpointNeeds)
{
	const char*		endpoint = NULL;
	elk_endpoint_t	options = { .name = "ep", .link.tcp.any_port = true };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "a", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "b", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "a", "ep"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "b", "ep"), ELK_OK);
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &options, &endpoint), ELK_OK);

	/* Served by the endpoint: it cannot lose its unit, or take the unit of the other device. */
	ASSERT_EQ(elk_set_ids(ts_ctx, "a", NULL, NULL, 0, ELK_IDS_REPLACE), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "needs a unit id") != NULL);
	ASSERT_EQ(elk_set_ids(ts_ctx, "a", NULL, &ELK_MODBUS_UNIT(2), 1, ELK_IDS_MERGE), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "already used") != NULL);
	ASSERT_EQ(elk_set_ids(ts_ctx, "a", NULL, &ELK_MODBUS_UNIT(3), 1, ELK_IDS_MERGE), ELK_OK);
}

TEST(ApiSetIdsSetsAPointTopicButNotItsModbusId)
{
	elk_point_t	point = { .name = "p", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 4) } };
	elk_point_t	out;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "d", &point), ELK_OK);

	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "p", &ELK_MQTT("/t"), 1, ELK_IDS_MERGE), ELK_OK);
	ASSERT(ts_point_at(ts_ctx, "d", 0, &out));
	ASSERT_EQ(out.ids[0].address, 4);
	ASSERT_EQ(strcmp(out.ids[1].mqtt, "/t"), 0);

	/* The same Modbus id is fine; another one, or none under replace, would move the point. */
	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "p", (elk_id_t[]){ ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 4) }, 1, ELK_IDS_MERGE), ELK_OK);
	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "p", &ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 9), 1, ELK_IDS_MERGE), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "p", &ELK_MQTT("/u"), 1, ELK_IDS_REPLACE), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "nope", &ELK_MQTT("/u"), 1, ELK_IDS_MERGE), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "p", &ELK_MQTT("+"), 1, ELK_IDS_MERGE), ELK_ERR_INVALID);

	/* An empty topic clears it. */
	ASSERT_EQ(elk_set_ids(ts_ctx, "d", "p", &ELK_MQTT(""), 1, ELK_IDS_MERGE), ELK_OK);
	ASSERT(ts_point_at(ts_ctx, "d", 0, &out));
	ASSERT_EQ(out.ids[1].protocol, ELK_PROTOCOL_NONE);
}
