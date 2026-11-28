/* Toolbox parity: faults, behaviours and config forms driven from the public C API. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "build_config.h"
#include "mogbus.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "util/rng.h"
#include "tests/tests_utils/test_support.h"
#include <arpa/inet.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

static mogbus_device_t*
new_device(mogbus_t** ctx)
{
	mogbus_device_t* dev = NULL;

	if (mogbus_create(ctx) != MOGBUS_OK ||
	    mogbus_add_device(*ctx, 1, "toolbox", &dev) != MOGBUS_OK)
		return NULL;
	return dev;
}

/* Runs a request through the Modbus path; returns the response length and the fault decision. */
static u32
handle(mogbus_device_t* dev, const u8* req, u32 len, u8* resp, fault_decision_t* decision)
{
	static rng_t	rng;

	rng_seed(&rng, 1);
	return modbus_handle_request((device_t*)dev, &rng, os_now_ms(), req, len, resp, decision);
}

static fault_decision_t
decide(mogbus_device_t* dev, const u8* req, u32 len)
{
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t decision;

	handle(dev, req, len, resp, &decision);
	return decision;
}

TEST(ToolboxFaultDefaults)
{
	mogbus_fault_t f = mogbus_fault_defaults(MOGBUS_FAULT_DELAY);

	ASSERT_EQ(f.percent == 100 && f.delay_ms == 0 && f.code == 0);
	ASSERT_EQ(f.mode == MOGBUS_CORRUPT_PDU && f.schedule_count == 0);
}

TEST(ToolboxSetAndClearFaultChangeTheResponse)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_device_info_t	info;
	mogbus_fault_t		f = mogbus_fault_defaults(MOGBUS_FAULT_EXCEPTION);
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16, .value = 7 };

	ASSERT_EQ(dev != NULL && mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).exception_code == 0);

	f.code = 6;
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_EXCEPTION, &f) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).exception_code == 6);
	ASSERT_EQ(mogbus_device_info(dev, &info));
	ASSERT_EQ(info.faults[MOGBUS_FAULT_EXCEPTION].present && info.faults[MOGBUS_FAULT_EXCEPTION].code == 6);
	ASSERT_EQ(info.faults[MOGBUS_FAULT_EXCEPTION].percent == 100 && !info.faults[MOGBUS_FAULT_EXCEPTION].scheduled);

	f.code = 4;	/* a second call replaces the fault of the kind */
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_EXCEPTION, &f) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).exception_code == 4);

	f = mogbus_fault_defaults(MOGBUS_FAULT_DELAY);
	f.delay_ms = 250;
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_DELAY, &f) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).delay_ms == 250);

	f = mogbus_fault_defaults(MOGBUS_FAULT_DROP);
	f.percent = 0;
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_DROP, &f) == MOGBUS_OK);
	ASSERT_EQ(!decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).drop);	/* 0 percent never fires */

	f = mogbus_fault_defaults(MOGBUS_FAULT_CORRUPT);
	f.mode = MOGBUS_CORRUPT_REGISTER;
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_CORRUPT, &f) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).corrupt != 0);

	f = mogbus_fault_defaults(MOGBUS_FAULT_SENSOR_DISCONNECT);
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_SENSOR_DISCONNECT, &f) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).sensor_disconnect);

	ASSERT_EQ(mogbus_device_clear_fault(dev, MOGBUS_FAULT_EXCEPTION) == MOGBUS_OK);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).exception_code == 0);
	ASSERT_EQ(mogbus_device_info(dev, &info) && !info.faults[MOGBUS_FAULT_EXCEPTION].present);
	ASSERT_EQ(mogbus_device_clear_fault(dev, MOGBUS_FAULT_EXCEPTION) == MOGBUS_OK);	/* idempotent */
	mogbus_destroy(ctx);
}

TEST(ToolboxFaultScheduleFiresForItsCountOnly)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_fault_t		f = mogbus_fault_defaults(MOGBUS_FAULT_DROP);
	mogbus_device_info_t	info;
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16 };

	ASSERT_EQ(dev != NULL && mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	f.percent = 0;
	f.schedule_count = 1;
	f.schedule[0].after_ms = 0;
	f.schedule[0].count = 2;
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_DROP, &f) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_info(dev, &info) && info.faults[MOGBUS_FAULT_DROP].scheduled);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).drop);
	ASSERT_EQ(decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).drop);
	ASSERT_EQ(!decide(dev, READ_HOLDING, sizeof(READ_HOLDING)).drop);
	mogbus_destroy(ctx);
}

TEST(ToolboxSetFaultRejectsInvalidFaults)
{
	static const struct
	{
		mogbus_fault_kind_t	kind;
		uint32_t		percent, delay_ms, code, steps, after, count;
		mogbus_corrupt_mode_t	mode;
		const char*		why;
	} cases[] = {
		{ MOGBUS_FAULT_DELAY,      100, 0,     0,  0, 0,        0, MOGBUS_CORRUPT_PDU, "delay_ms" },
		{ MOGBUS_FAULT_DELAY,      100, 60001, 0,  0, 0,        0, MOGBUS_CORRUPT_PDU, "delay_ms" },
		{ MOGBUS_FAULT_DROP,       100, 5,     0,  0, 0,        0, MOGBUS_CORRUPT_PDU, "delay_ms" },
		{ MOGBUS_FAULT_DROP,       100, 0,     4,  0, 0,        0, MOGBUS_CORRUPT_PDU, "code" },
		{ MOGBUS_FAULT_EXCEPTION,  100, 0,     0,  0, 0,        0, MOGBUS_CORRUPT_PDU, "code" },
		{ MOGBUS_FAULT_EXCEPTION,  100, 0,     9,  0, 0,        0, MOGBUS_CORRUPT_PDU, "reserved" },
		{ MOGBUS_FAULT_EXCEPTION,  100, 0,     12, 0, 0,        0, MOGBUS_CORRUPT_PDU, "code" },
		{ MOGBUS_FAULT_DROP,       101, 0,     0,  0, 0,        0, MOGBUS_CORRUPT_PDU, "percent" },
		{ MOGBUS_FAULT_DROP,       50,  0,     0,  1, 0,        1, MOGBUS_CORRUPT_PDU, "percent" },
		{ MOGBUS_FAULT_DROP,       0,   0,     0,  1, 0,        0, MOGBUS_CORRUPT_PDU, "schedule" },
		{ MOGBUS_FAULT_DROP,       0,   0,     0,  9, 0,        1, MOGBUS_CORRUPT_PDU, "schedule" },
		{ MOGBUS_FAULT_DROP,       0,   0,     0,  1, 86400001, 1, MOGBUS_CORRUPT_PDU, "schedule" },
		{ MOGBUS_FAULT_CORRUPT,    100, 0,     0,  0, 0,        0, (mogbus_corrupt_mode_t)7, "mode" },
		{ MOGBUS_FAULT_KIND_COUNT, 100, 0,     0,  0, 0,        0, MOGBUS_CORRUPT_PDU, "kind" },
	};
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_fault_t		f;

	ASSERT_EQ(dev != NULL);
	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		f = mogbus_fault_defaults(MOGBUS_FAULT_DROP);
		f.percent = cases[i].percent;
		f.delay_ms = cases[i].delay_ms;
		f.code = (uint8_t)cases[i].code;
		f.mode = cases[i].mode;
		f.schedule_count = cases[i].steps;
		for (uint32_t s = 0; s < cases[i].steps && s < MOGBUS_FAULT_MAX_STEPS; s++)
		{
			f.schedule[s].after_ms = cases[i].after;
			f.schedule[s].count = cases[i].count;
		}
		test_case = cases[i].why;
		ASSERT_EQ(mogbus_device_set_fault(dev, cases[i].kind, &f) == MOGBUS_ERR_INVALID);
		ASSERT_EQ(strstr(mogbus_last_error(ctx), cases[i].why) != NULL);
	}
	test_case = 0;
	f = mogbus_fault_defaults(MOGBUS_FAULT_DROP);
	ASSERT_EQ(mogbus_device_set_fault(NULL, MOGBUS_FAULT_DROP, &f) == MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_DROP, NULL) == MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_clear_fault(dev, MOGBUS_FAULT_KIND_COUNT) == MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_clear_fault(NULL, MOGBUS_FAULT_DROP) == MOGBUS_ERR_INVALID);
	mogbus_destroy(ctx);
}

TEST(ToolboxFaultsAreCheckedAgainstTheServersOfTheDevice)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_server_options_t	o = mogbus_server_options_defaults();
	mogbus_server_t*	server = NULL;
	mogbus_fault_t		f = mogbus_fault_defaults(MOGBUS_FAULT_DISCONNECT);
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16, .value = 0x1234 };
	u8			resp[MODBUS_MAX_PDU];
	u32			len = 0;
	int			fd;

	ASSERT_EQ(dev != NULL && mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	o.mode = MOGBUS_MODE_UDP;
	o.port = ts_free_port();
	ASSERT_EQ(mogbus_server_create(ctx, &o, &server) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_DISCONNECT, &f) == MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "disconnect") != NULL);
	f = mogbus_fault_defaults(MOGBUS_FAULT_CORRUPT);
	f.mode = MOGBUS_CORRUPT_CHECKSUM;
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_CORRUPT, &f) == MOGBUS_ERR_INVALID);
	mogbus_server_close(server);

	/* On TCP the same fault is valid and reaches the wire: the connection is closed without a reply. */
	o = mogbus_server_options_defaults();
	o.port = ts_free_port();
	ASSERT_EQ(mogbus_server_create(ctx, &o, &server) == MOGBUS_OK);
	f = mogbus_fault_defaults(MOGBUS_FAULT_DISCONNECT);
	ASSERT_EQ(mogbus_device_set_fault(dev, MOGBUS_FAULT_DISCONNECT, &f) == MOGBUS_OK);
	fd = ts_connect_loopback(o.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
	for (int i = 0; i < 50; i++)
		(void)mogbus_server_step(server, 10);
	ASSERT_EQ(!ts_mbap_recv(fd, 1, 7, resp, &len, 200));
	close(fd);

	ASSERT_EQ(mogbus_device_clear_fault(dev, MOGBUS_FAULT_DISCONNECT) == MOGBUS_OK);
	fd = ts_connect_loopback(o.port, AF_INET, 1000);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 1, 8, READ_HOLDING, sizeof(READ_HOLDING)));
	for (int i = 0; i < 50; i++)
		(void)mogbus_server_step(server, 10);
	ASSERT_EQ(ts_mbap_recv(fd, 1, 8, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[2] == 0x12 && resp[3] == 0x34);
	close(fd);
	mogbus_server_close(server);
	mogbus_destroy(ctx);
}

/* Reads one holding register through the Modbus path; returns the response length. */
static u32
read_holding(mogbus_device_t* dev, uint32_t address, u8* resp)
{
	const u8	req[5] = { FC_READ_HOLDING_REGISTERS, (u8)(address >> 8), (u8)address, 0, 1 };
	fault_decision_t decision;

	return handle(dev, req, sizeof(req), resp, &decision);
}

TEST(ToolboxSineAndLagPoints)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_point_t		p;
	double			v = 0;

	ASSERT_EQ(dev != NULL);
	/* Phase 90 degrees: the cycle starts at its peak, and a one-day period barely moves in the test. */
	p = (mogbus_point_t){ .space = MOGBUS_INPUT, .address = 0, .type = MOGBUS_TYPE_S16,
			      .kind = MOGBUS_POINT_SINE,
			      .sine = { .offset = 200, .amplitude = 30, .period_ms = 86400000, .phase_deg = 90 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_INPUT, 0, &v) == MOGBUS_OK && v == 230);

	/* A lag that follows a setpoint holding register, starting far from it. */
	p = (mogbus_point_t){ .space = MOGBUS_HOLDING, .address = 1, .type = MOGBUS_TYPE_U16, .value = 400 };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	p = (mogbus_point_t){ .space = MOGBUS_INPUT, .address = 1, .type = MOGBUS_TYPE_U16,
			      .kind = MOGBUS_POINT_LAG,
			      .lag = { .target_is_point = true, .target_space = MOGBUS_HOLDING, .target_address = 1,
				       .tau_ms = 86400000, .has_initial = true, .initial = 100 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_INPUT, 1, &v) == MOGBUS_OK && v >= 100 && v <= 101);

	/* A constant target with gain and offset: no initial means the lag starts at its goal 2*5+1. */
	p = (mogbus_point_t){ .space = MOGBUS_INPUT, .address = 2, .type = MOGBUS_TYPE_U16,
			      .kind = MOGBUS_POINT_LAG,
			      .lag = { .target = 5, .tau_ms = 1000, .gain = 2, .offset = 1 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_INPUT, 2, &v) == MOGBUS_OK && v == 11);

	/* Reported back by point_at with its parameters. */
	ASSERT_EQ(mogbus_device_point_at(dev, 0, &p) && p.kind == MOGBUS_POINT_SINE);
	ASSERT_EQ(p.sine.offset == 200 && p.sine.amplitude == 30 && p.sine.period_ms == 86400000);
	ASSERT_EQ(mogbus_device_point_at(dev, 2, &p) && p.kind == MOGBUS_POINT_LAG);
	ASSERT_EQ(p.lag.target_is_point && p.lag.target_address == 1 && p.lag.tau_ms == 86400000);
	ASSERT_EQ(p.lag.has_initial && p.lag.initial == 100 && p.lag.gain == 1);
	mogbus_destroy(ctx);
}

TEST(ToolboxSineAndLagRejectBadParameters)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_point_t		sine = { .space = MOGBUS_INPUT, .address = 0, .type = MOGBUS_TYPE_U16,
					 .kind = MOGBUS_POINT_SINE, .sine = { .amplitude = 1, .period_ms = 1000 } };
	mogbus_point_t		lag = { .space = MOGBUS_INPUT, .address = 0, .type = MOGBUS_TYPE_U16,
					.kind = MOGBUS_POINT_LAG, .lag = { .tau_ms = 1000 } };

	ASSERT_EQ(dev != NULL);
	sine.sine.period_ms = 0;
	ASSERT_EQ(mogbus_device_add_point(dev, &sine) == MOGBUS_ERR_INVALID);
	sine.sine.period_ms = 86400001;
	ASSERT_EQ(mogbus_device_add_point(dev, &sine) == MOGBUS_ERR_INVALID);
	sine.sine.period_ms = 1000;
	sine.sine.amplitude = 1.0 / 0.0;
	ASSERT_EQ(mogbus_device_add_point(dev, &sine) == MOGBUS_ERR_INVALID);
	sine.sine.amplitude = 1;
	sine.space = MOGBUS_COIL;
	sine.type = MOGBUS_TYPE_BOOL;
	ASSERT_EQ(mogbus_device_add_point(dev, &sine) == MOGBUS_ERR_INVALID);	/* bits cannot be modeled */
	lag.lag.tau_ms = 0;
	ASSERT_EQ(mogbus_device_add_point(dev, &lag) == MOGBUS_ERR_INVALID);
	lag.lag.tau_ms = 1000;
	lag.lag.target_is_point = true;
	lag.lag.target_space = MOGBUS_INPUT;
	lag.lag.target_address = 0;
	ASSERT_EQ(mogbus_device_add_point(dev, &lag) == MOGBUS_ERR_INVALID);	/* follows itself */
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "itself") != NULL);
	lag.lag.target_address = 70000;
	ASSERT_EQ(mogbus_device_add_point(dev, &lag) == MOGBUS_ERR_INVALID);
	lag.lag.target_is_point = false;
	lag.lag.target_address = 0;
	lag.lag.target = 1.0 / 0.0;
	ASSERT_EQ(mogbus_device_add_point(dev, &lag) == MOGBUS_ERR_INVALID);
	mogbus_destroy(ctx);
}

TEST(ToolboxNoiseStaysInsideItsAmplitudeAndDegradationFailsReads)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_point_t		p;
	u8			resp[MODBUS_MAX_PDU];
	double			v = 0;

	ASSERT_EQ(dev != NULL);
	p = (mogbus_point_t){ .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16, .value = 1000,
			      .noise = { .amplitude = 5, .every_ms = 1 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	for (int i = 0; i < 20; i++)
	{
		ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_HOLDING, 0, &v) == MOGBUS_OK);
		ASSERT_EQ(v >= 995 && v <= 1005);
		usleep(2000);
	}
	ASSERT_EQ(mogbus_device_point_at(dev, 0, &p) && p.kind == MOGBUS_POINT_MODEL);
	ASSERT_EQ(p.noise.amplitude == 5 && p.noise.every_ms == 1 && !p.noise.gaussian);

	/* Noise on a ramp keeps the ramp; the default sampling period is one second. */
	p = (mogbus_point_t){ .space = MOGBUS_HOLDING, .address = 1, .type = MOGBUS_TYPE_U16,
			      .kind = MOGBUS_POINT_RAMP, .noise = { .amplitude = 2, .gaussian = true },
			      .ramp = { .from = 100, .to = 100, .step = 1, .every_ms = 1000, .mode = MOGBUS_RAMP_HOLD } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_point_at(dev, 1, &p) && p.kind == MOGBUS_POINT_RAMP);
	ASSERT_EQ(p.noise.amplitude == 2 && p.noise.every_ms == 1000 && p.noise.gaussian);

	/* fail-after-ms 0: every client read of the point answers exception 04. */
	p = (mogbus_point_t){ .space = MOGBUS_HOLDING, .address = 5, .type = MOGBUS_TYPE_U16, .value = 3,
			      .degradation = { .has_fail = true, .fail_after_ms = 0 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(read_holding(dev, 5, resp) == 2 && resp[0] == (FC_READ_HOLDING_REGISTERS | 0x80) && resp[1] == 4);
	ASSERT_EQ(read_holding(dev, 0, resp) == 4);
	ASSERT_EQ(mogbus_device_point_at(dev, 2, &p) && p.degradation.has_fail && p.degradation.fail_after_ms == 0);

	/* A coil can get stuck; drift and noise are for registers only. */
	p = (mogbus_point_t){ .space = MOGBUS_COIL, .address = 0, .type = MOGBUS_TYPE_BOOL, .value = 1,
			      .degradation = { .has_stuck = true, .stuck_after_ms = 10 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	p = (mogbus_point_t){ .space = MOGBUS_COIL, .address = 1, .type = MOGBUS_TYPE_BOOL,
			      .degradation = { .drift_per_hour = 1 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	p = (mogbus_point_t){ .space = MOGBUS_COIL, .address = 1, .type = MOGBUS_TYPE_BOOL,
			      .noise = { .amplitude = 1 } };
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	mogbus_destroy(ctx);
}

TEST(ToolboxNoiseAndDegradationRejectBadParameters)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16 };

	ASSERT_EQ(dev != NULL);
	p.noise.amplitude = -1;
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	p.noise.amplitude = 1;
	p.noise.every_ms = 86400001;
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	p.noise.amplitude = 0;
	p.noise.every_ms = 0;
	p.degradation.noise_growth_per_hour = -1;
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	p.degradation.noise_growth_per_hour = 0;
	p.degradation.drift_per_hour = 0.0 / 0.0;
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	p.degradation.drift_per_hour = 0;
	p.kind = MOGBUS_POINT_CLOCK;
	p.noise.amplitude = 1;
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);	/* clock points are exact */
	p.kind = (mogbus_point_kind_t)99;
	p.noise.amplitude = 0;
	ASSERT_EQ(mogbus_device_add_point(dev, &p) == MOGBUS_ERR_INVALID);
	mogbus_destroy(ctx);
}

#if WITH_CONFIG
TEST(ToolboxAddFormsAddsPointsActionsAndFaults)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_device_info_t	info;
	mogbus_action_t		action;
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16, .value = 5 };
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	const u8		write_coil[] = { FC_WRITE_SINGLE_COIL, 0x00, 0x00, 0xFF, 0x00 };
	double			v = 0;

	ASSERT_EQ(dev != NULL && mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_forms(dev,
		"(holding 1 (static 7))\n"
		"(coil 0 (static #f)\n"
		"  (on-write (when self (set! (holding 0) 0) (set! self #f))))\n"
		"(fault (kind exception) (code 6) (percent 0))\n") == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_info(dev, &info));
	ASSERT_EQ(info.point_count[MOGBUS_HOLDING] == 2 && info.point_count[MOGBUS_COIL] == 1);
	ASSERT_EQ(info.faults[MOGBUS_FAULT_EXCEPTION].present && info.faults[MOGBUS_FAULT_EXCEPTION].code == 6);
	ASSERT_EQ(mogbus_device_action_at(dev, 0, &action) && action.on_write && action.address == 0);

	/* A client write of the coil runs the action: the holding register is cleared. */
	handle(dev, write_coil, sizeof(write_coil), resp, &decision);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_HOLDING, 0, &v) == MOGBUS_OK && v == 0);

	/* The same kind twice is rejected like in a config; set_fault is the way to replace it. */
	ASSERT_EQ(mogbus_device_add_forms(dev, "(fault (kind exception) (code 4))") == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "only one") != NULL);
	mogbus_destroy(ctx);
}

TEST(ToolboxAddFormsRunsAMachine)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16 };
	double			v = 0;

	ASSERT_EQ(dev != NULL && mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_forms(dev,
		"(machine blink\n"
		"  (initial on)\n"
		"  (state on (on-enter (set! (holding 0) 1)))\n"
		"  (state off (on-enter (set! (holding 0) 2)))\n"
		"  (transition on off (after-ms 40))\n"
		"  (transition off on (after-ms 40)))\n") == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_HOLDING, 0, &v) == MOGBUS_OK && v == 1);
	usleep(120000);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_HOLDING, 0, &v) == MOGBUS_OK && (v == 1 || v == 2));

	/* A second call adds another machine; a broken one is rejected and the first keeps running. */
	ASSERT_EQ(mogbus_device_add_forms(dev, "(holding 1 (static 0))") == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_forms(dev,
		"(machine broken (initial a) (state a (on-enter (set! (holding 9) 1))))") == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(mogbus_device_add_forms(dev,
		"(machine second (initial a) (state a (on-enter (set! (holding 1) 3))))") == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_HOLDING, 1, &v) == MOGBUS_OK && v == 3);
	usleep(100000);
	ASSERT_EQ(mogbus_device_get_value(dev, MOGBUS_HOLDING, 0, &v) == MOGBUS_OK && (v == 1 || v == 2));
	mogbus_destroy(ctx);
}

TEST(ToolboxAddFormsRejectsWhatTheDeviceAlreadyHas)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_point_t		p = { .space = MOGBUS_HOLDING, .address = 0, .type = MOGBUS_TYPE_U16 };
	mogbus_device_info_t	info;

	ASSERT_EQ(dev != NULL && mogbus_device_add_point(dev, &p) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(unit-id 9)") == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "unit-id") != NULL);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(any-unit on)") == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(servers \"a\")") == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(holding 0 (static 1))") == MOGBUS_ERR_CONFIG);	/* overlap */
	ASSERT_EQ(mogbus_device_add_forms(dev, "(holding 1 (static 1)") == MOGBUS_ERR_CONFIG);	/* syntax */
	ASSERT_EQ(mogbus_device_add_forms(dev, "(bogus 1)") == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(mogbus_device_add_forms(dev, NULL) == MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_add_forms(NULL, "(holding 2)") == MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_info(dev, &info) && info.unit_id == 1 && info.point_count[MOGBUS_HOLDING] == 1);
	ASSERT_EQ(mogbus_device_add_forms(dev, "") == MOGBUS_OK);
	mogbus_destroy(ctx);
}

TEST(ToolboxAddFormsTakesTopLevelDefineAction)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_action_t		action;

	ASSERT_EQ(dev != NULL);
	ASSERT_EQ(mogbus_device_add_forms(dev,
		"(define-action bump (param step 1) (set! self (+ self step)))\n"
		"(holding 0 (static 0) (on-read (bump (step 5))))\n") == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_action_at(dev, 0, &action) && !action.on_write && strcmp(action.name, "bump") == 0);
	ASSERT_EQ(action.param_count == 1 && strcmp(action.params[0].name, "step") == 0 &&
		  action.params[0].number == 5);
	mogbus_destroy(ctx);
}
TEST(ToolboxAddFormsNamesTheRemotesOfTheContext)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);
	mogbus_client_options_t	o   = mogbus_client_options_defaults();
	mogbus_remote_info_t	info;
	static const u8		write[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x00, 0x00, 0x2A };
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;

	ASSERT_EQ(dev != NULL);
	o.port = 1;
	ASSERT_EQ(mogbus_context_add_remote(ctx, "plc", &o, 1) == MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(holding 1 (static 0) (on-write (remote-write \"nope\" (holding 0) self)))")
		  == MOGBUS_ERR_CONFIG);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "nope") != NULL);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(holding 0 (static 0) (on-write (remote-write \"plc\" (holding 3) self)))")
		  == MOGBUS_OK);
	ASSERT_EQ(handle(dev, write, sizeof(write), resp, &decision) == sizeof(write));
	ASSERT_EQ(mogbus_remote_info(ctx, "plc", &info) == MOGBUS_OK);
	ASSERT_EQ(info.queued + info.sent == 1);
	mogbus_destroy(ctx);
}
#else
TEST(ToolboxAddFormsNeedsConfigSupport)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = new_device(&ctx);

	ASSERT_EQ(dev != NULL);
	ASSERT_EQ(mogbus_device_add_forms(dev, "(holding 1 (static 7))") == MOGBUS_ERR_UNSUPPORTED);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "WITH_CONFIG") != NULL);
	mogbus_destroy(ctx);
}
#endif
