#include "vtest.h"
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_case.h"
#include "device/action.h"
#include "device/device.h"
#include "device/fault.h"
#include "modbus/pdu.h"
#include "proto/proto_common.h"
#include "net/net_obs.h"
#include "proto/proto_obs.h"
#include "util/log.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

static net_obs_modbus_t g_modbus;	/* the protocol section of the test's obs, as the server owns it */

static s32
obs_init(net_obs_t* obs, const char* transport, device_t** devs, u32 count, const char* bind, u16 port)
{
	s32 rc = net_obs_init(obs, transport, bind, port);

	net_obs_modbus_attach(obs, &g_modbus, devs, count);
	return rc;
}

static void
obs_close(void* obs)
{
	net_obs_close(obs);
}

typedef struct probe_t probe_t;

/* What the test handler saw and does. */
struct probe_t
{
	u32		calls;
	u32		fired_calls;
	u32		plain_calls;
	bool		ok;		/* result of the handler */
	bool		write;		/* write `value` to holding 0 when fired */
	u16		value;
	fault_target_t	last_target;
	fault_request_t	last_request;
	bool		last_fired;
	bool		read_ramp;	/* read holding 30 (a ramp) when called */
	u16		ramp_seen;
};

static bool
probe_fn(void* user, device_t* dev, const fault_target_t* target, const fault_request_t* request, bool fired)
{
	probe_t* probe = user;

	probe->calls++;
	probe->last_target  = *target;
	probe->last_request = *request;
	probe->last_fired   = fired;
	if (probe->read_ramp)
		device_read(dev, SPACE_HOLDING, 30, 1, &probe->ramp_seen);
	if (fired)
		probe->fired_calls++;
	else
		probe->plain_calls++;
	if (fired &&
	    probe->write)
		device_write(dev, SPACE_HOLDING, 0, 1, &probe->value);
	return probe->ok;
}

/* Holding 0..3 = 10, 20, 30, 40; holding 10-11 = U32; input 0 = 7; coil 5. */
static device_t*
make_device(arena_t* arena)
{
	device_t*	dev = device_new(arena, 0);
	point_t		p   = { 0 };

	p.kind     = POINT_STATIC;
	p.readable = true;
	p.space    = SPACE_HOLDING;
	p.type     = VT_U16;
	for (u32 i = 0; i < 4; i++)
	{
		p.address      = i;
		p.static_value = 10.0 * (i + 1);
		ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	}
	p.type         = VT_U32;
	p.address      = 10;
	p.static_value = 100000;
	ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	p.space        = SPACE_INPUT;
	p.type         = VT_U16;
	p.address      = 0;
	p.static_value = 7;
	ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	p.space        = SPACE_COIL;
	p.type         = VT_BOOL;
	p.address      = 5;
	p.static_value = 1;
	ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	return dev;
}

static fault_custom_t
custom(const char* name, probe_t* probe)
{
	fault_custom_t fault = fault_custom_defaults();

	snprintf(fault.name, sizeof(fault.name), "%s", name);
	fault.fn   = probe_fn;
	fault.user = probe;
	return fault;
}

static void
install(device_t* dev, const fault_custom_t* fault)
{
	ASSERT_EQ(fault_custom_check(fault) == NULL);
	ASSERT_EQ(device_install_custom_fault(dev, fault));
}

static u32
ask(device_t* dev, rng_t* rng, u64 now_ms, u8 fc, u16 start, u16 qty, u8* resp, fault_decision_t* decision)
{
	u8 req[5] = { fc, (u8)(start >> 8), (u8)start, (u8)(qty >> 8), (u8)qty };

	return modbus_handle_request(dev, rng, now_ms, req, sizeof(req), resp, decision);
}

static u16
reg(const u8* resp, u32 index)
{
	return (u16)(resp[2 + 2 * index] << 8 | resp[3 + 2 * index]);
}

TEST(HandlerRunsBeforeProcessingAndChangesTheValueRead)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true, .write = true, .value = 999 };
	fault_custom_t	fault = custom("decouple", &probe);

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 2, resp, &d), 6);
	ASSERT_EQ(reg(resp, 0), 999);
	ASSERT_EQ(reg(resp, 1), 20);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(probe.calls, 1);
	ASSERT_EQ(probe.last_fired);
	ASSERT_EQ(probe.last_target.kind, FAULT_TARGET_DEVICE);
	ASSERT_EQ(probe.last_request.fc, FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(probe.last_request.space, SPACE_HOLDING);
	ASSERT_EQ(probe.last_request.address, 0);
	ASSERT_EQ(probe.last_request.count, 2);
}

TEST(HandlerSeesTimeDrivenPointsAtTheRequestTime)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true, .read_ramp = true };
	fault_custom_t	fault = custom("watch", &probe);
	point_t		p     = { 0 };

	p.kind     = POINT_RAMP;
	p.readable = true;
	p.space    = SPACE_HOLDING;
	p.type     = VT_U16;
	p.address  = 30;
	p.ramp  = (ramp_params_t){ .from = 0, .to = 100, .step = 1, .every_ms = 1000 };
	ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(ask(dev, &rng, 5000, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d), 4);
	ASSERT_EQ(probe.ramp_seen, 5);
	/* A later request at the same time reads the same value in the response. */
	ASSERT_EQ(ask(dev, &rng, 9000, FC_READ_HOLDING_REGISTERS, 30, 1, resp, &d), 4);
	ASSERT_EQ(probe.ramp_seen, 9);
	ASSERT_EQ(reg(resp, 0), 9);
}

TEST(FailedHandlerIsStillServedAndCounted)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = false };
	fault_custom_t	fault = custom("bad", &probe);

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d), 4);
	ASSERT_EQ(reg(resp, 0), 10);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(!d.drop);
	ASSERT_EQ(d.exception_code, 0);
}

TEST(HandlerRunsForEveryMatchingRequestWithFiredFalse)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("never", &probe);

	rng_seed(&rng, 1);
	fault.percent = 0;
	install(dev, &fault);
	for (u32 i = 0; i < 5; i++)
	{
		ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
		ASSERT_EQ(d.custom_fired, 0);
	}
	ASSERT_EQ(probe.calls, 5);
	ASSERT_EQ(probe.plain_calls, 5);
	ASSERT_EQ(probe.fired_calls, 0);
	ASSERT_EQ(!probe.last_fired);
}

TEST(EveryFirePatternAndFiltersKeepNonMatchingOutOfCounters)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("every", &probe);

	rng_seed(&rng, 1);
	fault.every    = 3;
	fault.fire     = 1;
	fault.fc_count = 1;
	fault.fcs[0]   = FC_READ_HOLDING_REGISTERS;
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	for (u32 i = 0; i < 5; i++)
	{
		ask(dev, &rng, 0, FC_READ_INPUT_REGISTERS, 0, 1, resp, &d);
		ASSERT_EQ(d.custom_fired, 0);
	}
	ASSERT_EQ(probe.calls, 1);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(probe.calls, 4);
	ASSERT_EQ(probe.fired_calls, 2);
}

TEST(ScheduleTriggerFiresByStep)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("sched", &probe);

	rng_seed(&rng, 1);
	fault.schedule_count = 1;
	fault.schedule[0]    = (trigger_step_t){ .after_ms = 100, .count = 2 };
	install(dev, &fault);
	ASSERT_EQ(dev->custom_faults.faults[0].schedule_id != 0);
	ask(dev, &rng, 99, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 100, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ask(dev, &rng, 101, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ask(dev, &rng, 102, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ASSERT_EQ(probe.calls, 4);
}

TEST(AddressFilterMatchesOverlappingRangesOfADeviceTarget)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("range", &probe);
	u8		diag[5]  = { FC_DIAGNOSTICS, 0, 0, 0x12, 0x34 };
	u8		mixed[9] = { 23, 0, 0, 0, 1, 0, 2, 0, 1 };	/* read 0, write 2 */

	rng_seed(&rng, 1);
	fault.address_filter = true;
	fault.address_first  = 2;
	fault.address_last   = 3;
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 2, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 1, 2, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 3, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 4, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	/* A request without a table range never matches an address filter. */
	modbus_handle_request(dev, &rng, 0, diag, sizeof(diag), resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	/* FC 23 matches by its write range too. */
	modbus_handle_request(dev, &rng, 0, mixed, sizeof(mixed), resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(probe.calls, 3);
}

TEST(DeviceTargetWithoutFiltersMatchesRequestsWithoutARange)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("all", &probe);
	u8		diag[5] = { FC_DIAGNOSTICS, 0, 0, 0x12, 0x34 };

	rng_seed(&rng, 1);
	install(dev, &fault);
	modbus_handle_request(dev, &rng, 0, diag, sizeof(diag), resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(!probe.last_request.has_range);
	ASSERT_EQ(probe.last_request.fc, FC_DIAGNOSTICS);
}

TEST(PointTargetMatchesOnlyRequestsTouchingThePoint)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("p", &probe);
	u8		diag[5]  = { FC_DIAGNOSTICS, 0, 0, 0x12, 0x34 };
	u8		mixed[9] = { 23, 0, 0, 0, 1, 0, 11, 0, 1 };	/* read 0, write 11 */

	rng_seed(&rng, 1);
	fault.target = (fault_target_t){ .kind = FAULT_TARGET_POINT, .space = SPACE_HOLDING, .address = 10 };
	install(dev, &fault);
	ASSERT_EQ(dev->custom_faults.faults[0].target.width, 2);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 8, 2, resp, &d);	/* 8-9: just before */
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 9, 2, resp, &d);	/* 9-10 */
	ASSERT_EQ(d.custom_fired, 1);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 11, 1, resp, &d);	/* second register of the point */
	ASSERT_EQ(d.custom_fired, 1);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 12, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 0, FC_READ_INPUT_REGISTERS, 10, 1, resp, &d);	/* other table */
	ASSERT_EQ(d.custom_fired, 0);
	ask(dev, &rng, 0, FC_READ_COILS, 10, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	modbus_handle_request(dev, &rng, 0, diag, sizeof(diag), resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	modbus_handle_request(dev, &rng, 0, mixed, sizeof(mixed), resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(probe.calls, 3);
	ASSERT_EQ(probe.last_target.kind, FAULT_TARGET_POINT);
	ASSERT_EQ(probe.last_target.address, 10);
	/* A write request touching the point matches as well (FC 06). */
	ask(dev, &rng, 0, FC_WRITE_SINGLE_REGISTER, 10, 0x0001, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	/* A second fault on a coil: only it matches a coil read (bit 1). */
	fault.target = (fault_target_t){ .kind = FAULT_TARGET_POINT, .space = SPACE_COIL, .address = 5 };
	snprintf(fault.name, sizeof(fault.name), "coil");
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_COILS, 4, 3, resp, &d);
	ASSERT_EQ(d.custom_fired, 2);
}

TEST(NoHandlerCallForBroadcastsListenOnlyAndGateways)
{
	static net_obs_t obs;
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	device_t*	devs[] = { dev };
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	u8		req[5] = { 3, 0, 0, 0, 1 };
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("all", &probe);

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(obs_init(&obs, "tcp", devs, 1, NULL, 0), 0);
	DEFER(obs_close, &obs);
	/* A broadcast has no rng. */
	modbus_handle_request(dev, NULL, 0, req, sizeof(req), resp, &d);
	ASSERT_EQ(probe.calls, 0);
	/* Listen-only. */
	dev->listen_only = true;
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(probe.calls, 0);
	ASSERT_EQ(d.custom_fired, 0);
	dev->listen_only = false;
	/* A gateway forwards instead of processing locally. */
	dev->gateway = true;
	ASSERT_EQ(net_handle_pdu(&obs, "peer", dev, dev->unit_id, &rng, 0, req, sizeof(req), resp, &d, NULL) > 0);
	ASSERT_EQ(probe.calls, 0);
	ASSERT_EQ(d.custom_fired, 0);
	dev->gateway = false;
	/* The same path on a local device decides, and the observability counter follows. */
	ASSERT_EQ(net_handle_pdu(&obs, "peer", dev, dev->unit_id, &rng, 0, req, sizeof(req), resp, &d, NULL), 4);
	ASSERT_EQ(probe.calls, 1);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(g_modbus.device[0].custom_faults, 1);
}

TEST(BuiltInRngOrderIsUnchangedWithoutCustomFaults)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	rng_t		ref;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;

	rng_seed(&rng, 42);
	rng_seed(&ref, 42);
	dev->faults.by_kind[FAULT_DROP]  = (fault_t){ .percent = 50 };
	dev->faults.by_kind[FAULT_DELAY] = (fault_t){ .percent = 30, .delay_ms = 10 };
	dev->faults.present = FAULT_BIT(FAULT_DELAY) | FAULT_BIT(FAULT_DROP);
	for (u32 i = 0; i < 64; i++)
	{
		/* Kinds draw in enum order: delay, then drop. */
		bool delay = rng_percent(&ref, 30);
		bool drop  = rng_percent(&ref, 50);

		ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
		ASSERT_MSG(d.drop == drop && (d.delay_ms != 0) == delay, "request %u", i);
	}
}

TEST(CustomFaultsRollBeforeTheBuiltInKinds)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	rng_t		ref;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("pct", &probe);

	rng_seed(&rng, 7);
	rng_seed(&ref, 7);
	fault.percent = 50;
	install(dev, &fault);
	dev->faults.by_kind[FAULT_DROP] = (fault_t){ .percent = 50 };
	dev->faults.present = FAULT_BIT(FAULT_DROP);
	for (u32 i = 0; i < 32; i++)
	{
		bool custom_fires = rng_percent(&ref, 50);
		bool drop         = rng_percent(&ref, 50);

		ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
		ASSERT_MSG(d.custom_fired == (custom_fires ? 1 : 0) && d.drop == drop, "request %u", i);
	}
}

TEST(CustomHandlersRunInInstallOrder)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		first  = { .ok = true, .write = true, .value = 111 };
	probe_t		second = { .ok = true, .write = true, .value = 222 };
	fault_custom_t	a = custom("a", &first);
	fault_custom_t	b = custom("b", &second);

	rng_seed(&rng, 1);
	install(dev, &a);
	install(dev, &b);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 3);
	ASSERT_EQ(reg(resp, 0), 222);
}

TEST(CheckRejectsInvalidFaults)
{
	probe_t		probe = { .ok = true };
	fault_custom_t	good  = custom("ok-name_1", &probe);
	fault_custom_t	f;

	ASSERT_EQ(fault_custom_check(&good) == NULL);
	f = good; f.name[0] = '\0';
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; memset(f.name, 'a', sizeof(f.name));
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; snprintf(f.name, sizeof(f.name), "bad name");
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.fn = NULL;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.percent = 101;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.every = 1;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.every = 4; f.fire = 4;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.every = 4; f.fire = 1; f.percent = 50;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.every = 4; f.fire = 1; f.schedule_count = 1;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.fc_count = 1; f.fcs[0] = 0;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.fc_count = FAULT_MAX_FCS + 1;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.address_filter = true; f.address_first = 5; f.address_last = 4;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.target.kind = FAULT_TARGET_COUNT;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.target = (fault_target_t){ .kind = FAULT_TARGET_POINT, .space = SPACE_COUNT };
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	f = good; f.target = (fault_target_t){ .kind = FAULT_TARGET_POINT, .space = SPACE_HOLDING };
	f.address_filter = true;
	ASSERT_EQ(fault_custom_check(&f) != NULL);
	ASSERT_EQ(strcmp(fault_target_kind_name(FAULT_TARGET_POINT), "point"), 0);
	ASSERT_EQ(strcmp(fault_target_kind_name(FAULT_TARGET_COUNT), ""), 0);
}

TEST(NullArgumentsAreRefusedNotDereferenced)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("a", &probe);
	u8		req[5] = { FC_READ_HOLDING_REGISTERS, 0, 0, 0, 1 };

	rng_seed(&rng, 1);
	ASSERT_EQ(device_install_custom_fault(NULL, &fault), false);
	ASSERT_EQ(device_install_custom_fault(dev, NULL), false);
	ASSERT_EQ(device_remove_custom_fault(NULL, "a"), false);
	ASSERT_EQ(device_remove_custom_fault(dev, NULL), false);
	ASSERT_EQ(fault_custom_check(NULL) != NULL, true);
	ASSERT_EQ(fault_custom_matches(NULL, &(fault_request_t){ 0 }), false);
	ASSERT_EQ(fault_custom_matches(&fault, NULL), false);
	ASSERT_EQ(fault_set_install_custom(NULL, &dev->fault_runtime, &fault), false);
	ASSERT_EQ(fault_set_install_custom(&dev->custom_faults, NULL, &fault), false);
	ASSERT_EQ(fault_set_install_custom(&dev->custom_faults, &dev->fault_runtime, NULL), false);
	ASSERT_EQ(fault_set_remove_custom(NULL, &dev->fault_runtime, "a"), false);
	ASSERT_EQ(fault_set_remove_custom(&dev->custom_faults, NULL, "a"), false);
	ASSERT_EQ(fault_set_remove_custom(&dev->custom_faults, &dev->fault_runtime, NULL), false);
	ASSERT_EQ(fault_request_describe(NULL, 5).fc, 0);
	ASSERT_EQ(fault_custom_run(NULL, &rng, 0, req, sizeof(req)), 0);
	ASSERT_EQ(fault_custom_run(dev, NULL, 0, req, sizeof(req)), 0);
	ASSERT_EQ(fault_custom_run(dev, &rng, 0, NULL, sizeof(req)), 0);
	ASSERT_EQ(dev->custom_faults.count, 0);
	ASSERT_EQ(device_install_fault_script(NULL, &fault, &(action_instance_t){ 0 }, NULL) != NULL, true);
	ASSERT_EQ(device_install_fault_script(dev, NULL, &(action_instance_t){ 0 }, NULL) != NULL, true);
	ASSERT_EQ(device_install_fault_script(dev, &fault, NULL, NULL) != NULL, true);
	ASSERT_EQ(device_script_make(dev, NULL, &(machine_def_t){ 0 }) != NULL, true);
	ASSERT_EQ(device_script_make(dev, &(action_instance_t){ 0 }, NULL) != NULL, true);
}

TEST(InstallReplacesByNameFillsRemovesAndChecksPointTargets)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("a", &probe);

	rng_seed(&rng, 1);
	fault.every = 3;
	fault.fire  = 1;
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(dev->fault_runtime.custom[0].seen, 2);
	/* Replacing restarts the trigger progress and keeps the slot. */
	install(dev, &fault);
	ASSERT_EQ(dev->custom_faults.count, 1);
	ASSERT_EQ(dev->fault_runtime.custom[0].seen, 0);
	for (u32 i = 1; i < FAULT_MAX_CUSTOM; i++)
	{
		snprintf(fault.name, sizeof(fault.name), "f%u", i);
		install(dev, &fault);
	}
	ASSERT_EQ(dev->custom_faults.count, FAULT_MAX_CUSTOM);
	snprintf(fault.name, sizeof(fault.name), "one-too-many");
	ASSERT_EQ(!device_install_custom_fault(dev, &fault));
	ASSERT_EQ(dev->custom_faults.count, FAULT_MAX_CUSTOM);
	ASSERT_EQ(!device_remove_custom_fault(dev, "unknown"));
	ASSERT_EQ(device_remove_custom_fault(dev, "f1"));
	ASSERT_EQ(dev->custom_faults.count, FAULT_MAX_CUSTOM - 1);
	ASSERT_EQ(strcmp(dev->custom_faults.faults[1].name, "f2"), 0);
	ASSERT_EQ(device_install_custom_fault(dev, &fault));
	/* A point target must name the first address of a configured point. */
	fault = custom("pt", &probe);
	ASSERT_EQ(device_remove_custom_fault(dev, "f2"));
	fault.target = (fault_target_t){ .kind = FAULT_TARGET_POINT, .space = SPACE_HOLDING, .address = 11 };
	ASSERT_EQ(!device_install_custom_fault(dev, &fault));	/* inside the U32, not its start */
	fault.target.address = 50;
	ASSERT_EQ(!device_install_custom_fault(dev, &fault));	/* nothing there */
	fault.target.address = 10;
	ASSERT_EQ(device_install_custom_fault(dev, &fault));
	/* An invalid fault is refused. */
	fault.fn = NULL;
	ASSERT_EQ(!device_install_custom_fault(dev, &fault));
}

TEST(DeviceRestartRearmsTheTriggerProgress)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("every", &probe);

	rng_seed(&rng, 1);
	fault.every = 3;
	fault.fire  = 1;
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	device_restart(dev, 0);
	ASSERT_EQ(dev->custom_faults.count, 1);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
}

TEST(FiredIsCountedInObservability)
{
	static net_obs_t obs;
	static char	text[16384];
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	device_t*	devs[] = { dev };
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("any", &probe);

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(obs_init(&obs, "tcp", devs, 1, NULL, 0), 0);
	DEFER(obs_close, &obs);
	for (u32 i = 0; i < 3; i++)
	{
		u32 len = ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);

		net_obs_request(&obs, "peer", dev, dev->unit_id, 3, resp, len, &d);
	}
	ASSERT_EQ(g_modbus.device[0].custom_faults, 3);
	ASSERT_EQ(net_obs_render_metrics(&obs, text, sizeof(text)) > 0);
	ASSERT_EQ(strstr(text, "elk_device_faults_total{unit=\"1\",kind=\"custom\"} 3") != NULL);
}

static void
capture_log(void* ctx, log_level_t level, const char* message)
{
	char*	text = ctx;
	size_t	used = strlen(text);

	(void)level;
	snprintf(text + used, 1024 - used, "%s\n", message);
}

static void
restore_log(void* unused)
{
	(void)unused;
	log_set_sink(NULL, NULL);
	log_set_level(LOG_LEVEL_INFO);
}

TEST(FiredCallsAreLoggedAtDebugLevelOkOrFailed)
{
	static char	text[1024];
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	probe_t		probe = { .ok = true };
	fault_custom_t	fault = custom("noisy", &probe);

	rng_seed(&rng, 1);
	text[0] = '\0';
	dev->request_unit = 1;	/* net_handle_pdu() sets it on the wire path */
	log_set_sink(capture_log, text);
	log_set_level(LOG_LEVEL_DEBUG);
	DEFER(restore_log, NULL);
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(strstr(text, "custom fault noisy (unit 1): handler ok") != NULL);
	probe.ok = false;
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(strstr(text, "custom fault noisy (unit 1): handler failed") != NULL);
	/* A call with fired false logs nothing. */
	text[0] = '\0';
	fault.percent = 0;
	install(dev, &fault);
	ask(dev, &rng, 0, FC_READ_HOLDING_REGISTERS, 0, 1, resp, &d);
	ASSERT_EQ(text[0], '\0');
}
