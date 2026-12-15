/* Custom fault handlers through the public C API. */
#define _GNU_SOURCE
#include "vtest.h"
#include "elk.h"
#include "modbus/pdu.h"
#include "api/elk_internal.h"
#include "os/os_time.h"
#include "util/rng.h"
#include "tests/tests_utils/test_support.h"
#include <stdio.h>
#include <string.h>

TS_CONTEXT_PER_TEST(ts_ctx)

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

/* Four holding registers 0..3 with the values 10, 20, 30, 40. */
static bool
four_registers(elk_t* ctx)
{

	if (elk_add_device(ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "faults") != ELK_OK)
		return false;
	for (uint32_t i = 0; i < 4; i++)
	{
		elk_point_t p = { .name = ts_point_name(ELK_HOLDING, i), .id.modbus.space = ELK_HOLDING, .id.modbus.address = i, .type = ELK_TYPE_U16,
				     .value.as_u16 = 10.0 * (i + 1), .readable = true };

		if (elk_device_add_point(ctx, "faults", &p) != ELK_OK)
			return false;
	}
	return true;
}

/* Runs a request through the Modbus path; returns the response length and the fault decision. */
static u32
handle(elk_t* ctx, const char* device, const u8* req, u32 len, u8* resp, fault_decision_t* decision)
{
	static rng_t	rng;

	rng_seed(&rng, 1);
	return modbus_handle_request(find_device_named(ctx, device), &rng, os_now_ms(), req, len, resp, decision);
}

typedef struct seen_t seen_t;
typedef struct coupling_t coupling_t;

/* What a test handler saw. */
struct seen_t
{
	uint32_t		calls;
	uint32_t		fired_calls;
	void*			user;
	elk_fault_target_t	target;
	elk_access_t		access;
	elk_result_t		set_result;	/* set_custom_fault() from inside the handler */
	elk_result_t		clear_result;	/* clear_custom_fault() from inside the handler */
	elk_result_t		ret;
};

static elk_result_t
record_fn(void* user, elk_t* ctx, const char* device, const elk_fault_target_t* target,
	  const elk_access_t* access, bool fired)
{
	seen_t*			seen  = user;
	elk_custom_fault_t	other = { 0 };

	seen->calls++;
	seen->fired_calls += fired ? 1 : 0;
	seen->user   = user;
	seen->target = *target;
	seen->access = *access;
	snprintf(other.name, sizeof(other.name), "inner");
	other.fn = record_fn;
	seen->set_result   = elk_device_set_custom_fault(ctx, device, &other);
	seen->clear_result = elk_device_clear_custom_fault(ctx, device, "record");
	return seen->ret;
}

static elk_custom_fault_t
custom(const char* name, elk_fault_fn fn, void* user)
{
	elk_custom_fault_t f = { 0 };

	snprintf(f.name, sizeof(f.name), "%s", name);
	f.fn   = fn;
	f.user = user;
	return f;
}

TEST(CustomFaultApiDefaults)
{
	seen_t			seen = { 0 };
	elk_custom_fault_t	f = custom("zero", record_fn, &seen);
	elk_custom_fault_t	back = { 0 };

	ASSERT_EQ(four_registers(ts_ctx), true);
	/* percent 0 means 100 and fire 0 means 1; the stored fault reports the effective values. */
	ASSERT_EQ(f.percent, 0);
	ASSERT_EQ(f.fire, 0);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 0, &back), true);
	ASSERT_EQ(back.percent, 100);
	ASSERT_EQ(back.fire, 1);
	f = (elk_custom_fault_t){ 0 };
	ASSERT_EQ(f.every, 0);
	ASSERT_EQ(f.schedule_count, 0);
	ASSERT_EQ(f.fc_count, 0);
	ASSERT_EQ(f.address_filter, false);
	ASSERT_EQ(f.target.kind, ELK_FAULT_TARGET_DEVICE);
	ASSERT_EQ(f.fn == NULL, true);
	ASSERT_EQ(f.name[0], 0);
}

TEST(CustomFaultApiSetsReplacesListsAndClears)
{
	seen_t			seen  = { 0 };
	seen_t			other = { 0 };
	elk_custom_fault_t	f = custom("temps", record_fn, &seen);
	elk_custom_fault_t	out;
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		req[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x03 };

	ASSERT_EQ(four_registers(ts_ctx), true);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 0);
	f.fc_count       = 1;
	f.fcs[0]         = FC_READ_HOLDING_REGISTERS;
	f.address_filter = true;
	f.address_first  = 0;
	f.address_last   = 3;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 1);
	handle(ts_ctx, "faults", req, sizeof(req), resp, &decision);
	ASSERT_EQ(seen.calls, 1);

	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 0, &out), true);
	ASSERT_EQ(strcmp(out.name, "temps"), 0);
	ASSERT_EQ(out.percent, 100);
	ASSERT_EQ(out.fc_count, 1);
	ASSERT_EQ(out.fcs[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(out.address_filter, true);
	ASSERT_EQ(out.address_first, 0);
	ASSERT_EQ(out.address_last, 3);
	ASSERT_EQ(out.target.kind, ELK_FAULT_TARGET_DEVICE);
	ASSERT_EQ(out.fn == record_fn, true);
	ASSERT_EQ(out.user == &seen, true);
	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 1, &out), false);

	f.user = &other;	/* the same name replaces */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 1);
	handle(ts_ctx, "faults", req, sizeof(req), resp, &decision);
	ASSERT_EQ(seen.calls, 1);
	ASSERT_EQ(other.calls, 1);

	f = custom("every3", record_fn, &other);
	f.every = 3;
	f.fire  = 2;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 2);
	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 1, &out), true);
	ASSERT_EQ(out.every, 3);
	ASSERT_EQ(out.fire, 2);

	ASSERT_EQ(elk_device_clear_custom_fault(ts_ctx, "faults", "temps"), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 1);
	ASSERT_EQ(elk_device_clear_custom_fault(ts_ctx, "faults", "temps"), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "temps") != NULL, "%s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_device_clear_custom_fault(ts_ctx, "faults", "every3"), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 0);
	seen.calls = other.calls = 0;
	handle(ts_ctx, "faults", req, sizeof(req), resp, &decision);
	ASSERT_EQ(seen.calls + other.calls, 0);
}

TEST(CustomFaultApiTableFullAndSlotsAreReused)
{
	seen_t			seen = { 0 };
	elk_custom_fault_t	f = custom("a", record_fn, &seen);
	elk_custom_fault_t	out;
	static const char*	names[] = { "a", "b", "c", "d" };

	ASSERT_EQ(four_registers(ts_ctx), true);
	for (uint32_t i = 0; i < ELK_CUSTOM_FAULT_MAX; i++)
	{
		snprintf(f.name, sizeof(f.name), "%s", names[i]);
		ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	}
	snprintf(f.name, sizeof(f.name), "e");
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), ELK_CUSTOM_FAULT_MAX);
	snprintf(f.name, sizeof(f.name), "c");	/* replacing in a full table still works */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	for (uint32_t round = 0; round < 20; round++)	/* many rounds keep working */
	{
		snprintf(f.name, sizeof(f.name), "%s", names[round % 4]);
		ASSERT_EQ(elk_device_clear_custom_fault(ts_ctx, "faults", f.name), ELK_OK);
		ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	}
	for (uint32_t i = 0; i < ELK_CUSTOM_FAULT_MAX; i++)
	{
		ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", i, &out), true);
		ASSERT_EQ(out.fn == record_fn, true);
		ASSERT_EQ(out.user == &seen, true);
	}
}

TEST(CustomFaultApiRejectsInvalidFaults)
{
	elk_custom_fault_t	f;

	ASSERT_EQ(four_registers(ts_ctx), true);
	f = custom("x", record_fn, NULL);
	ASSERT_EQ(elk_device_set_custom_fault(NULL, NULL, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_clear_custom_fault(ts_ctx, "faults", NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_clear_custom_fault(NULL, NULL, "x"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_custom_fault_count(NULL, NULL), 0);
	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 0, &f), false);
	ASSERT_EQ(elk_device_custom_fault_at(NULL, NULL, 0, &f), false);
	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 0, NULL), false);

	f = custom("x", NULL, NULL);	/* the handler is required */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("", record_fn, NULL);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("bad name", record_fn, NULL);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	memset(f.name, 'a', sizeof(f.name));	/* no terminating NUL */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.percent = 101;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.every = 3;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	f.percent = 50;	/* two triggers */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.fc_count = ELK_CUSTOM_FAULT_MAX_FCS + 1;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.schedule_count    = 1;
	f.schedule[0].count = 0;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f = custom("x", record_fn, NULL);
	f.target.kind = ELK_FAULT_TARGET_COUNT;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	ASSERT_MSG(elk_last_error(ts_ctx)[0] != '\0', "an error message is kept");
}

TEST(CustomFaultApiPointTargetMustBeAPoint)
{
	seen_t			seen = { 0 };
	elk_custom_fault_t	f = custom("p", record_fn, &seen);
	elk_custom_fault_t	out;
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		read1[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };
	static const u8		read2[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x02, 0x00, 0x01 };

	ASSERT_EQ(four_registers(ts_ctx), true);
	f.target.kind          = ELK_FAULT_TARGET_POINT;
	f.target.point.name    = ts_point_name(ELK_HOLDING, 9);	/* no such point */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	ASSERT_MSG(strstr(elk_last_error(ts_ctx), "point") != NULL, "%s", elk_last_error(ts_ctx));
	f.target.point.name    = ts_point_name(ELK_INPUT, 1);	/* no such point either */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	f.target.point.name = NULL;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_add_point(ts_ctx, "faults", &(elk_point_t){ .name = "scratch", .id.modbus.space = ELK_SPACE_NONE,
					       .type = ELK_TYPE_F32 }), ELK_OK);
	f.target.point.name = "scratch";	/* unmapped: no request can touch it */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 0);

	f.target.point.name = ts_point_name(ELK_HOLDING, 1);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(elk_device_custom_fault_at(ts_ctx, "faults", 0, &out), true);
	ASSERT_EQ(out.target.kind, ELK_FAULT_TARGET_POINT);
	ASSERT_EQ(strcmp(out.target.point.name, ts_point_name(ELK_HOLDING, 1)), 0);
	handle(ts_ctx, "faults", read2, sizeof(read2), resp, &decision);	/* another point: no match */
	ASSERT_EQ(seen.calls, 0);
	handle(ts_ctx, "faults", read1, sizeof(read1), resp, &decision);
	ASSERT_EQ(seen.calls, 1);
}

TEST(CustomFaultApiHandlerGetsTargetAccessFiredAndUser)
{
	seen_t			seen = { 0 };
	elk_custom_fault_t	f = custom("watch", record_fn, &seen);
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		read[]  = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x02 };
	static const u8		write[] = { FC_WRITE_SINGLE_REGISTER, 0x00, 0x02, 0x12, 0x34 };

	ASSERT_EQ(four_registers(ts_ctx), true);
	f.target.kind          = ELK_FAULT_TARGET_POINT;
	f.target.point.name    = ts_point_name(ELK_HOLDING, 2);
	f.every                = 2;	/* fires on the first of each two matching requests */
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);

	handle(ts_ctx, "faults", read, sizeof(read), resp, &decision);	/* addresses 1-2: touches point 2 */
	ASSERT_EQ(seen.calls, 1);
	ASSERT_EQ(seen.fired_calls, 1);
	ASSERT_EQ(seen.user == &seen, true);
	ASSERT_EQ(seen.target.kind, ELK_FAULT_TARGET_POINT);
	ASSERT_EQ(strcmp(seen.target.point.name, ts_point_name(ELK_HOLDING, 2)), 0);
	ASSERT_EQ(seen.access.kind, ELK_ACCESS_READ);
	ASSERT_EQ(seen.access.space, ELK_HOLDING);
	ASSERT_EQ(seen.access.address, 1);
	ASSERT_EQ(seen.access.count, 2);
	ASSERT_EQ(seen.access.function_code, FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(seen.access.target, ELK_TARGET_TABLE);
	ASSERT_EQ(seen.access.values == NULL, true);
	ASSERT_EQ(seen.access.data == NULL, true);
	ASSERT_EQ(decision.custom_fired, 1);

	handle(ts_ctx, "faults", write, sizeof(write), resp, &decision);	/* second match: not fired, still called */
	ASSERT_EQ(seen.calls, 2);
	ASSERT_EQ(seen.fired_calls, 1);
	ASSERT_EQ(seen.access.kind, ELK_ACCESS_WRITE);
	ASSERT_EQ(seen.access.address, 2);
	ASSERT_EQ(seen.access.count, 1);
	ASSERT_EQ(seen.access.function_code, FC_WRITE_SINGLE_REGISTER);
	ASSERT_EQ(decision.custom_fired, 0);
}

TEST(CustomFaultApiCannotBeChangedFromAHandler)
{
	seen_t			seen = { .ret = ELK_OK };
	elk_custom_fault_t	f = custom("record", record_fn, &seen);
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;

	ASSERT_EQ(four_registers(ts_ctx), true);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	handle(ts_ctx, "faults", READ_HOLDING, sizeof(READ_HOLDING), resp, &decision);
	ASSERT_EQ(seen.calls, 1);
	ASSERT_EQ(seen.set_result, ELK_ERR_INVALID);
	ASSERT_EQ(seen.clear_result, ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_custom_fault_count(ts_ctx, "faults"), 1);
	ASSERT_EQ(elk_device_clear_custom_fault(ts_ctx, "faults", "record"), ELK_OK);	/* fine outside a handler */
}

TEST(CustomFaultApiFailingHandlerIsStillServed)
{
	seen_t			seen = { .ret = ELK_ERR_INVALID };
	elk_custom_fault_t	f = custom("fails", record_fn, &seen);
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;

	ASSERT_EQ(four_registers(ts_ctx), true);
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(handle(ts_ctx, "faults", READ_HOLDING, sizeof(READ_HOLDING), resp, &decision), 4);
	ASSERT_EQ(resp[0], FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(resp[3], 10);
	ASSERT_EQ(decision.custom_fired, 1);
}

/* The program's own state for the coupled points example. */
struct coupling_t
{
	uint16_t frozen;
};

/* Holding 1 normally follows holding 0; while the fault fires it keeps `frozen`. */
static elk_result_t
decouple_fn(void* user, elk_t* ctx, const char* device, const elk_fault_target_t* target,
	    const elk_access_t* access, bool fired)
{
	coupling_t*	coupling = user;
	uint16_t	source   = 0;

	(void)target;
	(void)access;
	if (fired)
		return elk_device_write(ctx, device, ELK_HOLDING, 1, 1, &coupling->frozen);
	if (elk_device_read(ctx, device, ELK_HOLDING, 0, 1, &source) != ELK_OK)
		return ELK_ERR_INVALID;
	return elk_device_write(ctx, device, ELK_HOLDING, 1, 1, &source);
}

TEST(CustomFaultApiHandlerDecouplesTwoPointsWhileFiring)
{
	coupling_t		coupling = { .frozen = 777 };
	elk_custom_fault_t	f = custom("decouple", decouple_fn, &coupling);
	uint16_t		source = 55;
	u8			resp[MODBUS_MAX_PDU];
	fault_decision_t	decision;
	static const u8		read[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x01, 0x00, 0x01 };

	ASSERT_EQ(four_registers(ts_ctx), true);
	f.target.kind          = ELK_FAULT_TARGET_POINT;
	f.target.point.name    = ts_point_name(ELK_HOLDING, 1);
	f.every                = 2;
	ASSERT_EQ(elk_device_set_custom_fault(ts_ctx, "faults", &f), ELK_OK);
	ASSERT_EQ(elk_device_write(ts_ctx, "faults", ELK_HOLDING, 0, 1, &source), ELK_OK);

	handle(ts_ctx, "faults", read, sizeof(read), resp, &decision);	/* fires: the decoupled value 777 = 0x0309 */
	ASSERT_EQ(resp[2], 0x03);
	ASSERT_EQ(resp[3], 0x09);
	handle(ts_ctx, "faults", read, sizeof(read), resp, &decision);	/* does not fire: follows holding 0 */
	ASSERT_EQ(resp[2], 0);
	ASSERT_EQ(resp[3], 55);
}
