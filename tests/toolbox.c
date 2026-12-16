/* Toolbox parity: faults and behaviours driven from the public C API. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "api/elk_internal.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "util/rng.h"
#include "tests/tests_utils/test_support.h"
#include <arpa/inet.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

static const char*
new_device(elk_t* ctx)
{

	if (elk_add_device(ctx, &(elk_device_options_t){ .name = "toolbox", .ids = { ELK_MODBUS_UNIT(1) } }) != ELK_OK)
		return NULL;
	return "toolbox";
}

/* Runs a request through the Modbus path; returns the response length and the fault decision. */
static u32
handle(elk_t* ctx, const char* device, const u8* req, u32 len, u8* resp, fault_decision_t* decision)
{
	static rng_t	rng;

	rng_seed(&rng, 1);
	return modbus_handle_request(find_device_named(ctx, device), &rng, os_now_ms(), req, len, resp, decision);
}

static fault_decision_t
decide(elk_t* ctx, const char* device, const u8* req, u32 len)
{
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	handle(ctx, device, req, len, resp, &decision);
	return decision;
}

TEST(ToolboxFaultDefaults)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_fault_t	got;
	elk_fault_t	f = { 0 };

	/* A zeroed fault is a drop of every response: percent 0 means 100. */
	f.kind = ELK_FAULT_DROP;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_DROP, &got), ELK_OK);
	ASSERT_EQ(got.kind, ELK_FAULT_DROP);
	ASSERT_EQ(got.percent, 100);
	ASSERT_EQ(got.schedule_count, 0);
}

TEST(ToolboxSetAndClearFaultChangeTheResponse)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_fault_t		got;
	elk_fault_t		f = { 0 };
	elk_point_t		p = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 7, .readable = true };

	ASSERT_EQ(elk_device_add_point(ctx, device, &p) == ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).exception_code, 0);

	f.modbus_exception = 6;
	f.kind = ELK_FAULT_ERROR;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).exception_code, 6);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_ERROR, &got), ELK_OK);
	ASSERT_EQ(got.modbus_exception, 6);
	ASSERT_EQ(got.percent, 100);
	ASSERT_EQ(got.schedule_count, 0);

	f.modbus_exception = 4;	/* a second call replaces the fault of the kind */
	f.kind = ELK_FAULT_ERROR;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).exception_code, 4);

	f.modbus_exception = 2;
	f.kind = ELK_FAULT_ERROR;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).exception_code, 2);

	f.modbus_exception = 0;	/* no code: Modbus answers 04, Server Device Failure */
	f.kind = ELK_FAULT_ERROR;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).exception_code, 4);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_ERROR, &got), ELK_OK);
	ASSERT_EQ(got.modbus_exception, 0);

	f = (elk_fault_t){ 0 };
	f.delay_ms = 250;
	f.kind = ELK_FAULT_DELAY;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).delay_ms, 250);

	f = (elk_fault_t){ 0 };
	f.percent = 0;
	f.kind = ELK_FAULT_DROP;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).drop);	/* 0 percent means 100 */

	f = (elk_fault_t){ 0 };
	f.kind = ELK_FAULT_CORRUPT_REGISTER;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).corrupt != 0);

	f = (elk_fault_t){ 0 };
	f.kind = ELK_FAULT_SENSOR_DISCONNECT;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).sensor_disconnect);

	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE(device), ELK_FAULT_ERROR), ELK_OK);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).exception_code, 0);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_ERROR, &got), ELK_ERR_INVALID);
	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE(device), ELK_FAULT_ERROR), ELK_ERR_INVALID);	/* not set */
}

TEST(ToolboxFaultScheduleFiresForItsCountOnly)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_fault_t		f = { 0 };
	elk_fault_t		got;
	elk_point_t		p = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .readable = true };

	ASSERT_EQ(elk_device_add_point(ctx, device, &p) == ELK_OK);
	f.percent = 0;
	f.schedule_count = 1;
	f.schedule[0].after_ms = 0;
	f.schedule[0].count = 2;
	f.kind = ELK_FAULT_DROP;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_DROP, &got), ELK_OK);
	ASSERT_EQ(got.schedule_count, 1);
	ASSERT_EQ(got.percent, 0);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).drop);
	ASSERT_EQ(decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).drop);
	ASSERT_EQ(!decide(ctx, device, READ_HOLDING, sizeof(READ_HOLDING)).drop);
}

TEST(ToolboxSetFaultRejectsInvalidFaults)
{
	static const struct
	{
		elk_fault_kind_t	kind;
		uint32_t		percent, delay_ms, code, steps, after, count;
		const char*		why;
	} cases[] = {
		{ ELK_FAULT_DELAY,      100, 0,     0,  0, 0,        0, "delay_ms" },
		{ ELK_FAULT_DELAY,      100, 60001, 0,  0, 0,        0, "delay_ms" },
		{ ELK_FAULT_DROP,       100, 5,     0,  0, 0,        0, "delay_ms" },
		{ ELK_FAULT_DROP,       100, 0,     4,  0, 0,        0, "code" },
		{ ELK_FAULT_ERROR,      100, 0,     9,  0, 0,        0, "reserved" },
		{ ELK_FAULT_ERROR,      100, 0,     12, 0, 0,        0, "code" },
		{ ELK_FAULT_DROP,       101, 0,     0,  0, 0,        0, "percent" },
		{ ELK_FAULT_DROP,       50,  0,     0,  1, 0,        1, "percent" },
		{ ELK_FAULT_DROP,       0,   0,     0,  1, 0,        0, "schedule" },
		{ ELK_FAULT_DROP,       0,   0,     0,  9, 0,        1, "schedule" },
		{ ELK_FAULT_DROP,       0,   0,     0,  1, 86400001, 1, "schedule" },
		{ (elk_fault_kind_t)99, 100, 0,     0,  0, 0,        0, "kind" },
	};
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_fault_t		f;

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		f = (elk_fault_t){ 0 };
		f.percent = cases[i].percent;
		f.delay_ms = cases[i].delay_ms;
		f.modbus_exception = (uint8_t)cases[i].code;
		f.schedule_count = cases[i].steps;
		for (uint32_t s = 0; s < cases[i].steps && s < ELK_MAX_FAULT_STEPS; s++)
		{
			f.schedule[s].after_ms = cases[i].after;
			f.schedule[s].count = cases[i].count;
		}
		test_case = cases[i].why;
		f.kind = cases[i].kind;
		ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f) == ELK_ERR_INVALID);
		ASSERT_EQ(strstr(elk_last_error(ts_ctx), cases[i].why) != NULL);
	}
	test_case = 0;
	f = (elk_fault_t){ 0 };
	f.kind = ELK_FAULT_DROP;
	ASSERT_EQ(elk_set_fault(NULL, TS_DEVICE(NULL), &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE(device), ELK_FAULT_KIND_COUNT), ELK_ERR_INVALID);
	ASSERT_EQ(elk_clear_fault(NULL, TS_DEVICE(NULL), ELK_FAULT_DROP), ELK_ERR_INVALID);
}

TEST(ToolboxFaultsAreCheckedAgainstTheServersOfTheDevice)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_endpoint_options_t	o = { 0 };
	const char*	endpoint = NULL;
	elk_fault_t		f = { 0 };
	elk_point_t		p = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 0x1234, .readable = true };
	u8			resp[MODBUS_MAX_PDU];
	u32			len = 0;
	int			fd;

	ASSERT_EQ(elk_device_add_point(ctx, device, &p) == ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, device, "udp"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, device, "tcp"), ELK_OK);
	o.id = "udp";
	o.transport = ELK_TRANSPORT_UDP;
	o.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	f.kind = ELK_FAULT_DISCONNECT;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "disconnect") != NULL);
	f = (elk_fault_t){ 0 };
	f.kind = ELK_FAULT_CORRUPT_CHECKSUM;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_ERR_INVALID);
	elk_remove_endpoint(ts_ctx, endpoint);

	/* On TCP the same fault is valid and reaches the wire: the connection is closed without a reply. */
	o = (elk_endpoint_options_t){ 0 };
	o.id = "tcp";
	o.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &endpoint), ELK_OK);
	f = (elk_fault_t){ 0 };
	f.kind = ELK_FAULT_DISCONNECT;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	fd = ts_connect_loopback(o.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
	for (int i = 0; i < 50; i++)
		(void)elk_step(ts_ctx, 10);
	ASSERT_EQ(!ts_mbap_recv(fd, 1, 7, resp, &len, 200));

	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE(device), ELK_FAULT_DISCONNECT), ELK_OK);
	ts_defer_close_fd(&fd);
	fd = ts_connect_loopback(o.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 1, 8, READ_HOLDING, sizeof(READ_HOLDING)));
	for (int i = 0; i < 50; i++)
		(void)elk_step(ts_ctx, 10);
	ASSERT_EQ(ts_mbap_recv(fd, 1, 8, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[2] == 0x12 && resp[3] == 0x34);
}

/* Reads one holding register through the Modbus path; returns the response length. */
static u32
read_holding(elk_t* ctx, const char* device, uint32_t address, u8* resp)
{
	const u8	req[5] = { FC_READ_HOLDING_REGISTERS, (u8)(address >> 8), (u8)address, 0, 1 };
	fault_decision_t decision;

	return handle(ctx, device, req, sizeof(req), resp, &decision);
}

TEST(ToolboxSineAndLagPoints)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_point_t		p;
	double			v = 0;

	/* Phase 90 degrees: the cycle starts at its peak, and a one-day period barely moves in the test. */
	p = (elk_point_t){ .name = "pt1", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0), .type = ELK_TYPE_S16,
			      .kind = ELK_POINT_SINE,
			      .sine = { .offset = 200, .amplitude = 30, .period_ms = 86400000, .phase_deg = 90 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	ASSERT_EQ(ts_get_number(ctx, device, ELK_MODBUS_INPUT, 0, &v) == ELK_OK && v == 230);

	/* A lag that follows a setpoint holding register, starting far from it. */
	p = (elk_point_t){ .name = "pt2", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U16, .value.as_u16 = 400, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	p = (elk_point_t){ .name = "pt3", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 1), .type = ELK_TYPE_U16,
			      .kind = ELK_POINT_LAG,
			      .lag = { .target_point = "pt2",
				       .tau_ms = 86400000, .has_initial = true, .initial = 100 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	ASSERT_EQ(ts_get_number(ctx, device, ELK_MODBUS_INPUT, 1, &v) == ELK_OK && v >= 100 && v <= 101);

	/* A constant target with gain and offset: no initial means the lag starts at its goal 2*5+1. */
	p = (elk_point_t){ .name = "pt4", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 2), .type = ELK_TYPE_U16,
			      .kind = ELK_POINT_LAG,
			      .lag = { .target = 5, .tau_ms = 1000, .gain = 2, .offset = 1 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	ASSERT_EQ(ts_get_number(ctx, device, ELK_MODBUS_INPUT, 2, &v) == ELK_OK && v == 11);

	/* Reported back by point_at with its parameters. */
	ASSERT_EQ(ts_point_at(ctx, device, 0, &p) && p.kind == ELK_POINT_SINE);
	ASSERT_EQ(p.sine.offset == 200 && p.sine.amplitude == 30 && p.sine.period_ms == 86400000);
	ASSERT_EQ(ts_point_at(ctx, device, 2, &p) && p.kind == ELK_POINT_LAG);
	ASSERT_EQ(p.lag.target_point && strcmp(p.lag.target_point, "pt2") == 0 && p.lag.tau_ms == 86400000);
	ASSERT_EQ(p.lag.has_initial && p.lag.initial == 100 && p.lag.gain == 1);
}

TEST(ToolboxPointTypeErrorsNameTheTableAndTheType)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_point_t		discrete = { .name = "discrete", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 1), .value.as_u16 = 24, .readable = true };
	elk_point_t		holding = { .name = "holding", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 7), .type = ELK_TYPE_BOOL, .readable = true };

	ASSERT_EQ(elk_device_add_point(ctx, device, &discrete), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "discrete 1: discrete inputs need type bool") != NULL,
		   "got: %s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_device_add_point(ctx, device, &holding), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "holding 7: holding registers cannot be bool") != NULL,
		   "got: %s", elk_last_error(ts_ctx));
}

TEST(ToolboxSineAndLagRejectBadParameters)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_point_t		sine = { .name = "sine", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0), .type = ELK_TYPE_U16,
					 .kind = ELK_POINT_SINE, .sine = { .amplitude = 1, .period_ms = 1000 }, .readable = true };
	elk_point_t		lag = { .name = "lag", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0), .type = ELK_TYPE_U16,
					.kind = ELK_POINT_LAG, .lag = { .tau_ms = 1000 }, .readable = true };

	sine.sine.period_ms = 0;
	ASSERT_EQ(elk_device_add_point(ctx, device, &sine), ELK_ERR_INVALID);
	sine.sine.period_ms = 86400001;
	ASSERT_EQ(elk_device_add_point(ctx, device, &sine), ELK_ERR_INVALID);
	sine.sine.period_ms = 1000;
	sine.sine.amplitude = 1.0 / 0.0;
	ASSERT_EQ(elk_device_add_point(ctx, device, &sine), ELK_ERR_INVALID);
	sine.sine.amplitude = 1;
	sine.ids[0].protocol = ELK_PROTOCOL_MODBUS;
	sine.ids[0].space = ELK_MODBUS_COIL;
	sine.type = ELK_TYPE_BOOL;
	ASSERT_EQ(elk_device_add_point(ctx, device, &sine), ELK_ERR_INVALID);	/* bits cannot be modeled */
	lag.lag.tau_ms = 0;
	ASSERT_EQ(elk_device_add_point(ctx, device, &lag), ELK_ERR_INVALID);
	lag.lag.tau_ms = 1000;
	lag.lag.target_point = lag.name;
	ASSERT_EQ(elk_device_add_point(ctx, device, &lag), ELK_ERR_INVALID);	/* follows itself */
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "itself") != NULL);
	lag.lag.target_point = "nosuch";
	ASSERT_EQ(elk_device_add_point(ctx, device, &lag), ELK_ERR_INVALID);
	lag.lag.target_point = NULL;
	lag.lag.target = 1.0 / 0.0;
	ASSERT_EQ(elk_device_add_point(ctx, device, &lag), ELK_ERR_INVALID);
}

TEST(ToolboxNoiseStaysInsideItsAmplitudeAndDegradationFailsReads)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_point_t		p;
	u8			resp[MODBUS_MAX_PDU];
	double			v = 0;

	p = (elk_point_t){ .name = "pt5", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 1000,
			      .noise = { .amplitude = 5, .every_ms = 1 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	for (int i = 0; i < 20; i++)
	{
		ASSERT_EQ(ts_get_number(ctx, device, ELK_MODBUS_HOLDING, 0, &v), ELK_OK);
		ASSERT_EQ(v >= 995 && v <= 1005);
		usleep(2000);
	}
	ASSERT_EQ(ts_point_at(ctx, device, 0, &p) && p.kind == ELK_POINT_MODEL);
	ASSERT_EQ(p.noise.amplitude == 5 && p.noise.every_ms == 1 && !p.noise.gaussian);

	/* Noise on a ramp keeps the ramp; the default sampling period is one second. */
	p = (elk_point_t){ .name = "pt6", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U16,
			      .kind = ELK_POINT_RAMP, .noise = { .amplitude = 2, .gaussian = true },
			      .ramp = { .from = 100, .to = 100, .step = 1, .every_ms = 1000, .mode = ELK_RAMP_HOLD }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	ASSERT_EQ(ts_point_at(ctx, device, 1, &p) && p.kind == ELK_POINT_RAMP);
	ASSERT_EQ(p.noise.amplitude == 2 && p.noise.every_ms == 1000 && p.noise.gaussian);

	/* fail-after-ms 0: every client read of the point answers exception 04. */
	p = (elk_point_t){ .name = "pt7", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 5), .type = ELK_TYPE_U16, .value.as_u16 = 3,
			      .degradation = { .has_fail = true, .fail_after_ms = 0 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	ASSERT_EQ(read_holding(ctx, device, 5, resp) == 2 && resp[0] == (FC_READ_HOLDING_REGISTERS | 0x80) && resp[1] == 4);
	ASSERT_EQ(read_holding(ctx, device, 0, resp), 4);
	ASSERT_EQ(ts_point_at(ctx, device, 2, &p) && p.degradation.has_fail && p.degradation.fail_after_ms == 0);

	/* A coil can get stuck; drift and noise are for registers only. */
	p = (elk_point_t){ .name = "pt8", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL, .value.as_bool = true,
			      .degradation = { .has_stuck = true, .stuck_after_ms = 10 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_OK);
	p = (elk_point_t){ .name = "pt9", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 1), .type = ELK_TYPE_BOOL,
			      .degradation = { .drift_per_hour = 1 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
	p = (elk_point_t){ .name = "pt10", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 1), .type = ELK_TYPE_BOOL,
			      .noise = { .amplitude = 1 }, .readable = true };
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
}

TEST(ToolboxNoiseAndDegradationRejectBadParameters)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_point_t		p = { .name = "p", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .readable = true };

	p.noise.amplitude = -1;
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
	p.noise.amplitude = 1;
	p.noise.every_ms = 86400001;
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
	p.noise.amplitude = 0;
	p.noise.every_ms = 0;
	p.degradation.noise_growth_per_hour = -1;
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
	p.degradation.noise_growth_per_hour = 0;
	p.degradation.drift_per_hour = 0.0 / 0.0;
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
	p.degradation.drift_per_hour = 0;
	p.kind = ELK_POINT_CLOCK;
	p.noise.amplitude = 1;
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);	/* clock points are exact */
	p.kind = (elk_point_kind_t)99;
	p.noise.amplitude = 0;
	ASSERT_EQ(elk_device_add_point(ctx, device, &p), ELK_ERR_INVALID);
}

TEST(ToolboxCorruptKindsShareOneSlot)
{
	elk_t*			ctx    = ts_ctx;
	const char*		device = new_device(ctx);
	elk_fault_t		f = { .kind = ELK_FAULT_CORRUPT_PDU };
	elk_fault_t		got;

	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);
	f.kind = ELK_FAULT_CORRUPT_REGISTER;
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), &f), ELK_OK);	/* replaces the pdu one */
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_CORRUPT_REGISTER, &got), ELK_OK);
	ASSERT_EQ(got.kind, ELK_FAULT_CORRUPT_REGISTER);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_CORRUPT_PDU, &got), ELK_ERR_INVALID);
	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE(device), ELK_FAULT_CORRUPT_PDU), ELK_ERR_INVALID);	/* another kind */
	ASSERT_EQ(elk_clear_fault(ctx, TS_DEVICE(device), ELK_FAULT_CORRUPT_REGISTER), ELK_OK);
}

TEST(ToolboxFaultOwnerMustBeADeviceOrAnEndpoint)
{
	elk_t*		ctx    = ts_ctx;
	const char*	device = new_device(ctx);
	elk_fault_t	f = { .kind = ELK_FAULT_DROP };
	elk_fault_t	got;

	ASSERT_EQ(elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_REMOTE, device }, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_DEVICE, "nope" }, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_ENDPOINT, device }, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, NULL, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, TS_DEVICE(device), NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_clear_fault(ctx, NULL, ELK_FAULT_DROP), ELK_ERR_INVALID);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_DROP, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_get_fault(ctx, TS_DEVICE(device), ELK_FAULT_DROP, &got), ELK_ERR_INVALID);	/* not set */
}
