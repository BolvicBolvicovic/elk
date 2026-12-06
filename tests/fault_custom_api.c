/* Custom fault handlers through the public C API. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "mogbus.h"
#include "modbus/pdu.h"
#include "os/os_time.h"
#include "util/rng.h"
#include "tests/tests_utils/test_support.h"
#include <stdio.h>
#include <string.h>

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

/* Four holding registers 0..3 with the values 10, 20, 30, 40. */
static mogbus_device_t*
four_registers(mogbus_t** ctx)
{
	mogbus_device_t* dev = NULL;

	if (mogbus_create(ctx) != MOGBUS_OK ||
	    mogbus_add_device(*ctx, 1, "faults", &dev) != MOGBUS_OK)
		return NULL;
	for (uint32_t i = 0; i < 4; i++)
	{
		mogbus_point_t p = { .space = MOGBUS_HOLDING, .address = i, .type = MOGBUS_TYPE_U16,
				     .value = 10.0 * (i + 1) };

		if (mogbus_device_add_point(dev, &p) != MOGBUS_OK)
			return NULL;
	}
	return dev;
}

/* Runs a request through the Modbus path; returns the response length and the fault decision. */
static u32
handle(mogbus_device_t* dev, const u8* req, u32 len, u8* resp, fault_decision_t* decision)
{
	static rng_t	rng;

	rng_seed(&rng, 1);
	return modbus_handle_request(dev, &rng, os_now_ms(), req, len, resp, decision);
}

/* What a test handler saw. */
typedef struct seen_t
{
	uint32_t		calls;
	uint32_t		fired_calls;
	void*			user;
	mogbus_fault_target_t	target;
	mogbus_access_t		access;
	mogbus_result_t		set_result;	/* set_custom_fault() from inside the handler */
	mogbus_result_t		clear_result;	/* clear_custom_fault() from inside the handler */
	mogbus_result_t		ret;
} seen_t;

static mogbus_result_t
record_fn(void* user, mogbus_device_t* dev, const mogbus_fault_target_t* target,
	  const mogbus_access_t* access, bool fired)
{
	seen_t*			seen  = user;
	mogbus_custom_fault_t	other = mogbus_custom_fault_defaults();

	seen->calls++;
	seen->fired_calls += fired ? 1 : 0;
	seen->user   = user;
	seen->target = *target;
	seen->access = *access;
	snprintf(other.name, sizeof(other.name), "inner");
	other.fn = record_fn;
	seen->set_result   = mogbus_device_set_custom_fault(dev, &other);
	seen->clear_result = mogbus_device_clear_custom_fault(dev, "record");
	return seen->ret;
}

static mogbus_custom_fault_t
custom(const char* name, mogbus_fault_fn fn, void* user)
{
	mogbus_custom_fault_t f = mogbus_custom_fault_defaults();

	snprintf(f.name, sizeof(f.name), "%s", name);
	f.fn   = fn;
	f.user = user;
	return f;
}

TEST(CustomFaultApiDefaults)
{
	mogbus_custom_fault_t f = mogbus_custom_fault_defaults();

	ASSERT_EQ(f.percent, 100);
	ASSERT_EQ(f.fire, 1);
	ASSERT_EQ(f.every, 0);
	ASSERT_EQ(f.schedule_count, 0);
	ASSERT_EQ(f.fc_count, 0);
	ASSERT_EQ(f.address_filter, false);
	ASSERT_EQ(f.target.kind, MOGBUS_FAULT_TARGET_DEVICE);
	ASSERT_EQ(f.fn == NULL, true);
	ASSERT_EQ(f.name[0], 0);
}

TEST(CustomFaultApiSetsReplacesListsAndClears)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	seen_t			seen  = { 0 };
	seen_t			other = { 0 };
	mogbus_custom_fault_t	f = custom("temps", record_fn, &seen);
	mogbus_custom_fault_t	out;
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x03 };

	ASSERT_EQ(dev != NULL, true);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 0);
	f.fc_count       = 1;
	f.fcs[0]         = FC_READ_HOLDING_REGISTERS;
	f.address_filter = true;
	f.address_first  = 0;
	f.address_last   = 3;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 1);
	handle(dev, req, sizeof(req), resp, &decision);
	ASSERT_EQ(seen.calls, 1);

	ASSERT_EQ(mogbus_device_custom_fault_at(dev, 0, &out), true);
	ASSERT_EQ(strcmp(out.name, "temps"), 0);
	ASSERT_EQ(out.percent, 100);
	ASSERT_EQ(out.fc_count, 1);
	ASSERT_EQ(out.fcs[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(out.address_filter, true);
	ASSERT_EQ(out.address_first, 0);
	ASSERT_EQ(out.address_last, 3);
	ASSERT_EQ(out.target.kind, MOGBUS_FAULT_TARGET_DEVICE);
	ASSERT_EQ(out.fn == record_fn, true);
	ASSERT_EQ(out.user == &seen, true);
	ASSERT_EQ(mogbus_device_custom_fault_at(dev, 1, &out), false);

	f.user = &other;	/* the same name replaces */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 1);
	handle(dev, req, sizeof(req), resp, &decision);
	ASSERT_EQ(seen.calls, 1);
	ASSERT_EQ(other.calls, 1);

	f = custom("every3", record_fn, &other);
	f.every = 3;
	f.fire  = 2;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 2);
	ASSERT_EQ(mogbus_device_custom_fault_at(dev, 1, &out), true);
	ASSERT_EQ(out.every, 3);
	ASSERT_EQ(out.fire, 2);

	ASSERT_EQ(mogbus_device_clear_custom_fault(dev, "temps"), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 1);
	ASSERT_EQ(mogbus_device_clear_custom_fault(dev, "temps"), MOGBUS_ERR_INVALID);
	ASSERT_MSG(strstr(mogbus_last_error(ctx), "temps") != NULL, "%s", mogbus_last_error(ctx));
	ASSERT_EQ(mogbus_device_clear_custom_fault(dev, "every3"), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 0);
	seen.calls = other.calls = 0;
	handle(dev, req, sizeof(req), resp, &decision);
	ASSERT_EQ(seen.calls + other.calls, 0);
}

TEST(CustomFaultApiTableFullAndSlotsAreReused)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	seen_t			seen = { 0 };
	mogbus_custom_fault_t	f = custom("a", record_fn, &seen);
	mogbus_custom_fault_t	out;
	static const char*	names[] = { "a", "b", "c", "d" };

	ASSERT_EQ(dev != NULL, true);
	for (uint32_t i = 0; i < MOGBUS_CUSTOM_FAULT_MAX; i++)
	{
		snprintf(f.name, sizeof(f.name), "%s", names[i]);
		ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	}
	snprintf(f.name, sizeof(f.name), "e");
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), MOGBUS_CUSTOM_FAULT_MAX);
	snprintf(f.name, sizeof(f.name), "c");	/* replacing in a full table still works */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	for (uint32_t round = 0; round < 20; round++)	/* many rounds keep working */
	{
		snprintf(f.name, sizeof(f.name), "%s", names[round % 4]);
		ASSERT_EQ(mogbus_device_clear_custom_fault(dev, f.name), MOGBUS_OK);
		ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	}
	for (uint32_t i = 0; i < MOGBUS_CUSTOM_FAULT_MAX; i++)
	{
		ASSERT_EQ(mogbus_device_custom_fault_at(dev, i, &out), true);
		ASSERT_EQ(out.fn == record_fn, true);
		ASSERT_EQ(out.user == &seen, true);
	}
}

TEST(CustomFaultApiRejectsInvalidFaults)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	mogbus_custom_fault_t	f;

	ASSERT_EQ(dev != NULL, true);
	f = custom("x", record_fn, NULL);
	ASSERT_EQ(mogbus_device_set_custom_fault(NULL, &f), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, NULL), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_clear_custom_fault(dev, NULL), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_clear_custom_fault(NULL, "x"), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_custom_fault_count(NULL), 0);
	ASSERT_EQ(mogbus_device_custom_fault_at(dev, 0, &f), false);
	ASSERT_EQ(mogbus_device_custom_fault_at(NULL, 0, &f), false);
	ASSERT_EQ(mogbus_device_custom_fault_at(dev, 0, NULL), false);

	f = custom("x", NULL, NULL);	/* the handler is required */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("", record_fn, NULL);
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("bad name", record_fn, NULL);
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	memset(f.name, 'a', sizeof(f.name));	/* no terminating NUL */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.percent = 101;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.every = 3;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	f.percent = 50;	/* two triggers */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.fc_count = MOGBUS_CUSTOM_FAULT_MAX_FCS + 1;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.schedule_count    = 1;
	f.schedule[0].count = 0;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.target.kind = MOGBUS_FAULT_TARGET_COUNT;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	ASSERT_MSG(mogbus_last_error(ctx)[0] != '\0', "an error message is kept");
}

TEST(CustomFaultApiPointTargetMustBeAPoint)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	seen_t			seen = { 0 };
	mogbus_custom_fault_t	f = custom("p", record_fn, &seen);
	mogbus_custom_fault_t	out;
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		read1[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	static const u8		read2[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x02, 0x00, 0x01 };

	ASSERT_EQ(dev != NULL, true);
	f.target.kind          = MOGBUS_FAULT_TARGET_POINT;
	f.target.point.space   = MOGBUS_HOLDING;
	f.target.point.address = 9;	/* no such point */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	ASSERT_MSG(strstr(mogbus_last_error(ctx), "point") != NULL, "%s", mogbus_last_error(ctx));
	f.target.point.space   = MOGBUS_INPUT;	/* wrong table */
	f.target.point.address = 1;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	f.target.point.space = (mogbus_space_t)99;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 0);

	f.target.point.space = MOGBUS_HOLDING;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_custom_fault_at(dev, 0, &out), true);
	ASSERT_EQ(out.target.kind, MOGBUS_FAULT_TARGET_POINT);
	ASSERT_EQ(out.target.point.space, MOGBUS_HOLDING);
	ASSERT_EQ(out.target.point.address, 1);
	handle(dev, read2, sizeof(read2), resp, &decision);	/* another point: no match */
	ASSERT_EQ(seen.calls, 0);
	handle(dev, read1, sizeof(read1), resp, &decision);
	ASSERT_EQ(seen.calls, 1);
}

TEST(CustomFaultApiHandlerGetsTargetAccessFiredAndUser)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	seen_t			seen = { 0 };
	mogbus_custom_fault_t	f = custom("watch", record_fn, &seen);
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		read[]  = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x02 };
	static const u8		write[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x02, 0x12, 0x34 };

	ASSERT_EQ(dev != NULL, true);
	f.target.kind          = MOGBUS_FAULT_TARGET_POINT;
	f.target.point.space   = MOGBUS_HOLDING;
	f.target.point.address = 2;
	f.every                = 2;	/* fires on the first of each two matching requests */
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);

	handle(dev, read, sizeof(read), resp, &decision);	/* addresses 1-2: touches point 2 */
	ASSERT_EQ(seen.calls, 1);
	ASSERT_EQ(seen.fired_calls, 1);
	ASSERT_EQ(seen.user == &seen, true);
	ASSERT_EQ(seen.target.kind, MOGBUS_FAULT_TARGET_POINT);
	ASSERT_EQ(seen.target.point.space, MOGBUS_HOLDING);
	ASSERT_EQ(seen.target.point.address, 2);
	ASSERT_EQ(seen.access.kind, MOGBUS_ACCESS_READ);
	ASSERT_EQ(seen.access.space, MOGBUS_HOLDING);
	ASSERT_EQ(seen.access.address, 1);
	ASSERT_EQ(seen.access.count, 2);
	ASSERT_EQ(seen.access.function_code, FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(seen.access.target, MOGBUS_TARGET_TABLE);
	ASSERT_EQ(seen.access.values == NULL, true);
	ASSERT_EQ(seen.access.data == NULL, true);
	ASSERT_EQ(decision.custom_fired, 1);

	handle(dev, write, sizeof(write), resp, &decision);	/* second match: not fired, still called */
	ASSERT_EQ(seen.calls, 2);
	ASSERT_EQ(seen.fired_calls, 1);
	ASSERT_EQ(seen.access.kind, MOGBUS_ACCESS_WRITE);
	ASSERT_EQ(seen.access.address, 2);
	ASSERT_EQ(seen.access.count, 1);
	ASSERT_EQ(seen.access.function_code, FC_WRITE_SINGLE_REGISTER);
	ASSERT_EQ(decision.custom_fired, 0);
}

TEST(CustomFaultApiCannotBeChangedFromAHandler)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	seen_t			seen = { .ret = MOGBUS_OK };
	mogbus_custom_fault_t	f = custom("record", record_fn, &seen);
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;

	ASSERT_EQ(dev != NULL, true);
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	handle(dev, READ_HOLDING, sizeof(READ_HOLDING), resp, &decision);
	ASSERT_EQ(seen.calls, 1);
	ASSERT_EQ(seen.set_result, MOGBUS_ERR_INVALID);
	ASSERT_EQ(seen.clear_result, MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_device_custom_fault_count(dev), 1);
	ASSERT_EQ(mogbus_device_clear_custom_fault(dev, "record"), MOGBUS_OK);	/* fine outside a handler */
}

TEST(CustomFaultApiFailingHandlerIsStillServed)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	seen_t			seen = { .ret = MOGBUS_ERR_INVALID };
	mogbus_custom_fault_t	f = custom("fails", record_fn, &seen);
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;

	ASSERT_EQ(dev != NULL, true);
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	ASSERT_EQ(handle(dev, READ_HOLDING, sizeof(READ_HOLDING), resp, &decision), 4);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(resp[3], 10);
	ASSERT_EQ(decision.custom_fired, 1);
}

/* The program's own state for the coupled points example. */
typedef struct coupling_t
{
	uint16_t frozen;
} coupling_t;

/* Holding 1 normally follows holding 0; while the fault fires it keeps `frozen`. */
static mogbus_result_t
decouple_fn(void* user, mogbus_device_t* dev, const mogbus_fault_target_t* target,
	    const mogbus_access_t* access, bool fired)
{
	coupling_t*	coupling = user;
	uint16_t	source   = 0;

	(void)target;
	(void)access;
	if (fired)
		return mogbus_device_write(dev, MOGBUS_HOLDING, 1, 1, &coupling->frozen);
	if (mogbus_device_read(dev, MOGBUS_HOLDING, 0, 1, &source) != MOGBUS_OK)
		return MOGBUS_ERR_INVALID;
	return mogbus_device_write(dev, MOGBUS_HOLDING, 1, 1, &source);
}

TEST(CustomFaultApiHandlerDecouplesTwoPointsWhileFiring)
{
	mogbus_t*		ctx = NULL;
	mogbus_device_t*	dev = four_registers(&ctx);
	DEFER(ts_defer_destroy, &ctx);
	coupling_t		coupling = { .frozen = 777 };
	mogbus_custom_fault_t	f = custom("decouple", decouple_fn, &coupling);
	uint16_t		source = 55;
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		read[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };

	ASSERT_EQ(dev != NULL, true);
	f.target.kind          = MOGBUS_FAULT_TARGET_POINT;
	f.target.point.space   = MOGBUS_HOLDING;
	f.target.point.address = 1;
	f.every                = 2;
	ASSERT_EQ(mogbus_device_set_custom_fault(dev, &f), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_write(dev, MOGBUS_HOLDING, 0, 1, &source), MOGBUS_OK);

	handle(dev, read, sizeof(read), resp, &decision);	/* fires: the decoupled value 777 = 0x0309 */
	ASSERT_EQ(resp[2], 0x03);
	ASSERT_EQ(resp[3], 0x09);
	handle(dev, read, sizeof(read), resp, &decision);	/* does not fire: follows holding 0 */
	ASSERT_EQ(resp[2], 0);
	ASSERT_EQ(resp[3], 55);
}
