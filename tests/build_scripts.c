/* Machines, point actions and defined actions as the text fields of an elk_options_t (elk_build()). */
#define _GNU_SOURCE
#include "api/elk_internal.h"
#include "device/device.h"
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "build_config.h"
#include "elk.h"
#include "modbus/pdu.h"
#include "util/rng.h"
#include "tests/tests_utils/test_support.h"
#include <string.h>

TS_CONTEXT_PER_TEST(ts_ctx)

static u8
read_register(device_t* dev, u64 now_ms, u16 address, u16* value)
{
	u8	req[5] = { 3, (u8)(address >> 8), (u8)address, 0, 1 };
	u8	resp[260];

	modbus_handle_pdu(dev, now_ms, req, 5, resp);
	if (resp[0] & 0x80)
		return resp[1];
	*value = (u16)((resp[2] << 8) | resp[3]);
	return 0;
}

static const char*	COUNTER =
	"(define-action \"counter\"\n"
	"  (param step 1)\n"
	"  (param limit 65535)\n"
	"  (var n 0)\n"
	"  (set! n (if (>= (+ n step) limit) 0 (+ n step)))\n"
	"  (set! self n))";

#if WITH_CONFIG

TEST(BuildPointActionsUseDefinedActionsAndInlineBodies)
{
	elk_t*				ctx = NULL;
	const char* const		defined[] = { COUNTER };
	const elk_point_t		points[] = {
		{ .name = "reads", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16 },
		{ .name = "wraps", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U16 },
		{ .name = "double", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 2), .type = ELK_TYPE_U16 },
	};
	const elk_point_action_t	actions[] = {
		{ .point = "reads", .trigger = ELK_ACTION_ON_READ, .body = "(counter (step 5))" },
		{ .point = "wraps", .trigger = ELK_ACTION_ON_READ, .body = "(counter (limit 3))" },
		{ .point = "double", .trigger = ELK_ACTION_ON_READ, .body = "(set! self (* 2 (holding 0)))" },
	};
	const elk_device_options_t	device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) },
						   .points = points, .point_count = 3,
						   .point_actions = actions, .point_action_count = 3 };
	device_t*			dev;
	u16				value = 0;

	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1,
					      .defined_actions = defined, .defined_action_count = 1 }, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	dev = find_device_named(ctx, "d");
	ASSERT(dev != NULL);
	ASSERT_EQ(read_register(dev, 1000, 0, &value), 0);
	ASSERT_EQ(value, 5);
	ASSERT_EQ(read_register(dev, 1001, 0, &value), 0);
	ASSERT_EQ(value, 10);
	/* Each use is its own instance with its own params: limit 3 wraps. */
	ASSERT_EQ(read_register(dev, 1002, 1, &value), 0);
	ASSERT_EQ(value, 1);
	ASSERT_EQ(read_register(dev, 1003, 1, &value), 0);
	ASSERT_EQ(value, 2);
	ASSERT_EQ(read_register(dev, 1004, 1, &value), 0);
	ASSERT_EQ(value, 0);
	ASSERT_EQ(read_register(dev, 1005, 2, &value), 0);
	ASSERT_EQ(value, 20);
}

TEST(BuildMachineDrivesPointsFromItsText)
{
	elk_t*				ctx = NULL;
	const char* const		machines[] = {
		"(machine lamp (initial off)"
		"  (state off (on-enter (set! (discrete 0) #f)))"
		"  (state on (on-enter (set! (discrete 0) #t)))"
		"  (transition off on (when (coil 0)))"
		"  (transition on off (when (not (coil 0)))))" };
	const elk_point_t		points[] = {
		{ .name = "switch", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_COIL, 0), .type = ELK_TYPE_BOOL },
		{ .name = "lamp", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_DISCRETE, 0), .type = ELK_TYPE_BOOL },
	};
	const elk_device_options_t	device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) },
						   .points = points, .point_count = 2,
						   .machines = machines, .machine_count = 1 };
	device_t*			dev;
	elk_value_t			value = { 0 };

	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	dev = find_device_named(ctx, "d");
	ASSERT(dev != NULL);
	ASSERT(dev->machines != NULL);
	ASSERT_EQ(dev->machines->count, 1);
	device_tick(dev, dev->start_ms + 10);
	ASSERT_EQ(elk_device_read(ctx, "d", "lamp", &value), ELK_OK);
	ASSERT_EQ(value.value.as_bool, false);
	ASSERT_EQ(elk_device_write(ctx, "d", "switch", &ELK_BOOL(true), ELK_WRITE_HOST_OWNED), ELK_OK);
	device_tick(dev, dev->start_ms + 20);
	device_tick(dev, dev->start_ms + 30);
	ASSERT_EQ(elk_device_read(ctx, "d", "lamp", &value), ELK_OK);
	ASSERT_EQ(value.value.as_bool, true);
}

TEST(BuildScriptErrorsNameTheDeviceAndTheText)
{
	elk_t*				ctx = NULL;
	const elk_point_t		points[] = {
		{ .name = "reads", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16 },
		{ .name = "ro", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 0), .type = ELK_TYPE_U16 },
		{ .name = "loose", .type = ELK_TYPE_U16 },
	};
	const char* const		not_a_machine[] = { "(device \"x\")" };
	const char* const		two_forms[] = { "(machine a) (machine b)" };
	const char* const		syntax[] = { "(machine a" };
	const char* const		bad_define[] = { "(machine a)" };
	const struct { elk_point_action_t action; const char* wanted; } cases[] = {
		{ { "reads", ELK_ACTION_ON_READ, "(nope)" }, "unknown action nope" },
		{ { "nobody", ELK_ACTION_ON_READ, "(set! self 1)" }, "point 'nobody' is not a point of device 'd'" },
		{ { "ro", ELK_ACTION_ON_WRITE, "(set! self 1)" }, "on-write is only valid on a writable point" },
		{ { "loose", ELK_ACTION_ON_READ, "(set! self 1)" }, "needs a Modbus id" },
		{ { "reads", (elk_action_trigger_t)9, "(set! self 1)" }, "trigger is neither" },
		{ { "reads", ELK_ACTION_ON_READ, "(set! self 1) )" }, "line 1" },
	};
	elk_device_options_t		device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) }, .points = points, .point_count = 3 };

	for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++)
	{
		device.point_actions = &cases[i].action;
		device.point_action_count = 1;
		ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_ERR_INVALID);
		ASSERT(ctx == NULL);
		ASSERT_MSG(strstr(elk_last_error(NULL), "devices[d]") != NULL &&
			   strstr(elk_last_error(NULL), cases[i].wanted) != NULL, "case %zu: %s", i, elk_last_error(NULL));
	}
	device.point_actions = NULL;
	device.point_action_count = 0;
	device.machines = not_a_machine;
	device.machine_count = 1;
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "must be a (machine ...) form") != NULL);
	device.machines = two_forms;
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "must be exactly one form") != NULL);
	device.machines = syntax;
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "syntax error") != NULL);
	device.machines = NULL;
	device.machine_count = 0;
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1,
					      .defined_actions = bad_define, .defined_action_count = 1 }, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "must be a (define-action ...) form") != NULL);
	/* A count without an array is refused before anything is built. */
	device.machine_count = 1;
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(NULL), "machine_count is not 0 but machines is NULL") != NULL);
}

TEST(BuildFunctionCasesAnswerFromConfigText)
{
	elk_t*				ctx = NULL;
	const elk_point_t		points[] = {
		{ .name = "level", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 7 },
	};
	const elk_function_t		functions[] = {
		{ .name = "hello", .id.modbus = 0x41, .cases = "(on (modbus \"01\") (reply \"AA BB\"))" },
		{ .name = "level", .id.modbus = 0x42, .cases = "(on (modbus \"\") (registers holding 0 1))" },
	};
	const elk_device_options_t	device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) }, .points = points, .point_count = 1,
						   .functions = functions, .function_count = 2 };
	device_t*			dev;
	u8				req[2] = { 0x41, 0x01 };
	u8				resp[260];

	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	dev = find_device_named(ctx, "d");
	ASSERT(dev != NULL);
	ASSERT_EQ(modbus_handle_pdu(dev, 1000, req, 2, resp), 3);
	ASSERT_EQ(resp[1], 0xAA);
	ASSERT_EQ(resp[2], 0xBB);
	req[0] = 0x42;
	ASSERT_EQ(modbus_handle_pdu(dev, 1001, req, 1, resp) > 0, true);
	ASSERT_EQ(resp[2], 0);
	ASSERT_EQ(resp[3], 7);
}

TEST(FunctionCasesAndCallbackAreExclusiveAndErrorsNameTheText)
{
	elk_function_t		f = { .name = "x", .id.modbus = 0x41 };

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_function(ts_ctx, "d", &f), ELK_ERR_INVALID);		/* neither */
	f.cases = "(on (modbus \"01\") (reply \"AA\")";
	ASSERT_EQ(elk_device_add_function(ts_ctx, "d", &f), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "function 'x'") != NULL);
	ASSERT(strstr(elk_last_error(ts_ctx), "syntax error") != NULL);
	f.cases = "(on (modbus \"01\") (frobnicate))";
	ASSERT_EQ(elk_device_add_function(ts_ctx, "d", &f), ELK_ERR_INVALID);
	f.cases = "(on (modbus \"01\") (reply \"AA\"))";
	ASSERT_EQ(elk_device_add_function(ts_ctx, "d", &f), ELK_OK);
	ASSERT_EQ(elk_device_add_function(ts_ctx, "d", &f), ELK_ERR_INVALID);		/* the name is taken */
}

static elk_result_t
never(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access, bool fired)
{
	(void)user; (void)ctx; (void)device; (void)point; (void)access; (void)fired;
	return ELK_OK;
}

TEST(CustomFaultScriptRunsLikeTheConfigForm)
{
	elk_t*				ctx = NULL;
	const elk_point_t		points[] = {
		{ .name = "a", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .value.as_u16 = 11 },
		{ .name = "b", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 1), .type = ELK_TYPE_U16, .value.as_u16 = 22 },
	};
	const elk_custom_fault_t	faults[] = {
		{ .name = "freeze", .point = "b", .percent = 100,
		  .script = "(set! (holding 1) 777)" },
	};
	const elk_device_options_t	device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) }, .points = points, .point_count = 2,
						   .custom_faults = faults, .custom_fault_count = 1 };
	elk_custom_fault_t		bad = { .name = "bad", .script = "(set! (holding 9) 1)" };
	device_t*			dev;
	u16				value = 0;

	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_OK);
	DEFER(ts_defer_destroy, &ctx);
	dev = find_device_named(ctx, "d");
	ASSERT(dev != NULL);
	{
		/* Custom faults run in the request path, before the PDU is handled. */
		u8			req[5] = { 3, 0, 1, 0, 1 };
		u8			resp[260];
		rng_t			rng;
		fault_decision_t	decision = { 0 };

		rng_seed(&rng, 1);
		ASSERT_EQ(read_register(dev, 1000, 1, &value), 0);
		ASSERT_EQ(value, 22);
		modbus_handle_request(dev, &rng, 1001, req, sizeof(req), resp, &decision);
		ASSERT_EQ(resp[2], 0x03);
		ASSERT_EQ(resp[3], 0x09);	/* 777 */
		ASSERT_EQ(decision.custom_fired, 1);
	}
	/* One of fn and script; else_script needs a script; a bad statement names the fault. */
	bad.fn = never;
	ASSERT_EQ(elk_set_custom_fault(ctx, "d", &bad), ELK_ERR_INVALID);
	bad.fn = NULL;
	bad.script = NULL;
	bad.else_script = "(set! (holding 0) 1)";
	ASSERT_EQ(elk_set_custom_fault(ctx, "d", &bad), ELK_ERR_INVALID);
	bad.script = "(set! (holding 9) 1)";
	ASSERT_EQ(elk_set_custom_fault(ctx, "d", &bad), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ctx), "custom fault 'bad'") != NULL);
}

TEST(AddDeviceTakesInlinePointActionsAtRunTime)
{
	const elk_point_t		points[] = {
		{ .name = "reads", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16 },
	};
	elk_point_action_t		action = { .point = "reads", .trigger = ELK_ACTION_ON_READ, .body = "(set! self 7)" };
	elk_device_options_t		device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) }, .points = points, .point_count = 1,
						   .point_actions = &action, .point_action_count = 1 };
	device_t*			dev;
	u16				value = 0;

	ASSERT_EQ(elk_add_device(ts_ctx, &device), ELK_OK);
	dev = find_device_named(ts_ctx, "d");
	ASSERT(dev != NULL);
	ASSERT_EQ(read_register(dev, 1000, 0, &value), 0);
	ASSERT_EQ(value, 7);
	/* A defined action is a field of elk_options_t: here there is none to name. */
	device.name = "e";
	device.ids[0] = ELK_MODBUS_UNIT(2);
	action.body = "(counter)";
	ASSERT_EQ(elk_add_device(ts_ctx, &device), ELK_ERR_INVALID);
	ASSERT(strstr(elk_last_error(ts_ctx), "unknown action counter") != NULL);
	ASSERT(find_device_named(ts_ctx, "e") == NULL);
}

#else

TEST(BuildWithoutConfigRefusesScripts)
{
	const elk_function_t		cases = { .name = "f", .id.modbus = 0x41, .cases = "(on (modbus \"01\") (echo))" };
	const elk_custom_fault_t	script = { .name = "s", .script = "(set! (holding 0) 1)" };

	elk_t*				ctx = NULL;
	const char* const		machines[] = { "(machine m)" };
	const elk_device_options_t	device = { .name = "d", .ids = { ELK_MODBUS_UNIT(1) },
						   .machines = machines, .machine_count = 1 };
	const char* const		defined[] = { COUNTER };

	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &device, .device_count = 1 }, &ctx), ELK_ERR_UNSUPPORTED);
	ASSERT(ctx == NULL);
	ASSERT_EQ(elk_build(&(elk_options_t){ .devices = &(elk_device_options_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } },
					      .device_count = 1, .defined_actions = defined, .defined_action_count = 1 }, &ctx),
		  ELK_ERR_UNSUPPORTED);
	ASSERT(strstr(elk_last_error(NULL), "WITH_CONFIG=0") != NULL);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_function(ts_ctx, "d", &cases), ELK_ERR_UNSUPPORTED);
	ASSERT_EQ(elk_set_custom_fault(ts_ctx, "d", &script), ELK_ERR_UNSUPPORTED);
}

#endif
