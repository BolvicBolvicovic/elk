#include "vtest.h"
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_case.h"
#include "device/device.h"
#include "device/fault.h"
#include "modbus/pdu.h"
#include "net/net_obs.h"
#include "util/rng.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

static void
obs_close(void* obs)
{
	net_obs_close(obs);
}

/* Holding 0..3 = 10, 20, 30, 40; input 0 = 7. */
static device_t*
make_device(arena_t* arena)
{
	device_t*	dev = device_new(arena, 0);
	point_t		p   = { 0 };

	p.kind  = POINT_STATIC;
	p.space = SPACE_HOLDING;
	p.type  = VT_U16;
	for (u32 i = 0; i < 4; i++)
	{
		p.address      = i;
		p.static_value = 10.0 * (i + 1);
		ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	}
	p.space        = SPACE_INPUT;
	p.address      = 0;
	p.static_value = 7;
	ASSERT_SUCCESS(device_add_point(dev, &p) == NULL);
	return dev;
}

static fault_custom_t
custom(const char* name, fault_effect_t effect)
{
	fault_custom_t fault = fault_custom_defaults();

	snprintf(fault.name, sizeof(fault.name), "%s", name);
	fault.effect_count = 1;
	fault.effects[0]   = effect;
	return fault;
}

static void
install(device_t* dev, const fault_custom_t* fault)
{
	ASSERT_EQ(fault_custom_check(fault) == NULL);
	ASSERT_EQ(device_install_custom_fault(dev, fault));
}

static u32
send(device_t* dev, rng_t* rng, u64 now_ms, u8 fc, u16 start, u16 qty, u8* resp,
     fault_decision_t* decision)
{
	u8 req[5] = { fc, (u8)(start >> 8), (u8)start, (u8)(qty >> 8), (u8)qty };

	return modbus_handle_request(dev, rng, now_ms, req, sizeof(req), resp, decision);
}

static u16
reg(const u8* resp, u32 index)
{
	return (u16)(resp[2 + 2 * index] << 8 | resp[3 + 2 * index]);
}

TEST(CustomSetReplacesRegisterValue)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("set", (fault_effect_t){ FAULT_EFFECT_SET, 1, 999 });

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(send(dev, &rng, 0, 3, 0, 4, resp, &d), 10);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(reg(resp, 0), 10);
	ASSERT_EQ(reg(resp, 1), 999);
	ASSERT_EQ(reg(resp, 2), 30);
	/* Address 1 is outside this read: untouched. */
	ASSERT_EQ(send(dev, &rng, 0, 3, 2, 2, resp, &d), 6);
	ASSERT_EQ(reg(resp, 0), 30);
	ASSERT_EQ(reg(resp, 1), 40);
	/* The device tables never change. */
	ASSERT_EQ(send(dev, &rng, 0, 4, 0, 1, resp, &d), 4);
	ASSERT_EQ(reg(resp, 0), 7);
}

TEST(CustomSwapExchangesTwoRegisters)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("swap", (fault_effect_t){ FAULT_EFFECT_SWAP, 0, 3 });

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(send(dev, &rng, 0, 3, 0, 4, resp, &d), 10);
	ASSERT_EQ(reg(resp, 0), 40);
	ASSERT_EQ(reg(resp, 1), 20);
	ASSERT_EQ(reg(resp, 2), 30);
	ASSERT_EQ(reg(resp, 3), 10);
	/* Only one of the two addresses is in range: the response is unchanged. */
	ASSERT_EQ(send(dev, &rng, 0, 3, 0, 2, resp, &d), 6);
	ASSERT_EQ(reg(resp, 0), 10);
	ASSERT_EQ(reg(resp, 1), 20);
}

TEST(CustomDropAndDelayAreDecided)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	drop  = custom("drop", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });
	fault_custom_t	delay = custom("slow", (fault_effect_t){ FAULT_EFFECT_DELAY_MS, 250, 0 });

	rng_seed(&rng, 1);
	install(dev, &delay);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.delay_ms, 250);
	ASSERT_EQ(!d.drop);
	ASSERT_EQ(dev->diag_no_response_count, 0);

	install(dev, &drop);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);
	ASSERT_EQ(d.custom_fired, 3);
	ASSERT_EQ(dev->diag_no_response_count, 1);
}

TEST(CustomDelayIsCapped)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	a = custom("a", (fault_effect_t){ FAULT_EFFECT_DELAY_MS, 40000, 0 });
	fault_custom_t	b = custom("b", (fault_effect_t){ FAULT_EFFECT_DELAY_MS, 40000, 0 });

	rng_seed(&rng, 1);
	install(dev, &a);
	install(dev, &b);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.delay_ms, FAULT_MAX_DELAY_MS);
}

TEST(CustomExceptionIsAccountedLikeBuiltIn)
{
	arena_t*	arena_a = ARENA_ALLOC();
	arena_t*	arena_b = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena_a);
	DEFER(ts_defer_arena_release, &arena_b);
	device_t*	builtin  = make_device(arena_a);
	device_t*	via_custom = make_device(arena_b);
	rng_t		rng;
	u8		resp_a[MODBUS_MAX_PDU];
	u8		resp_b[MODBUS_MAX_PDU];
	fault_decision_t da;
	fault_decision_t db;
	fault_custom_t	fault = custom("exc", (fault_effect_t){ FAULT_EFFECT_EXCEPTION, 6, 0 });

	rng_seed(&rng, 1);
	builtin->faults.by_kind[FAULT_EXCEPTION] = (fault_t){ .exception_code = 6, .percent = 100 };
	builtin->faults.present |= FAULT_BIT(FAULT_EXCEPTION);
	install(via_custom, &fault);

	ASSERT_EQ(send(builtin, &rng, 0, 3, 0, 1, resp_a, &da), 2);
	ASSERT_EQ(send(via_custom, &rng, 0, 3, 0, 1, resp_b, &db), 2);
	ASSERT_EQ(resp_a, resp_b, 2);
	ASSERT_EQ(resp_b[0], 0x83);
	ASSERT_EQ(resp_b[1], 6);
	ASSERT_EQ(db.exception_code, da.exception_code);
	ASSERT_EQ(via_custom->diag_exception_count, builtin->diag_exception_count);
	ASSERT_EQ(via_custom->diag_busy_count, builtin->diag_busy_count);
	ASSERT_EQ(via_custom->com_event_count, builtin->com_event_count);
	ASSERT_EQ(via_custom->message_count, builtin->message_count);
}

TEST(BuiltInExceptionWinsOverCustom)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("exc", (fault_effect_t){ FAULT_EFFECT_EXCEPTION, 2, 0 });

	rng_seed(&rng, 1);
	dev->faults.by_kind[FAULT_EXCEPTION] = (fault_t){ .exception_code = 4, .percent = 100 };
	dev->faults.present |= FAULT_BIT(FAULT_EXCEPTION);
	install(dev, &fault);
	ASSERT_EQ(send(dev, &rng, 0, 3, 0, 1, resp, &d), 2);
	ASSERT_EQ(resp[1], 4);
	ASSERT_EQ(d.exception_code, 4);
	ASSERT_EQ(d.custom_fired, 1);
}

TEST(CustomEveryFirePatternRepliesToEveryThirdRequestOnly)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("third", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

	rng_seed(&rng, 1);
	fault.every = 3;
	fault.fire  = 2;
	install(dev, &fault);
	for (u32 i = 0; i < 9; i++)
	{
		send(dev, &rng, 0, 3, 0, 1, resp, &d);
		ASSERT_MSG(d.drop == (i % 3 != 2), "request %u", i);
	}
}

TEST(CustomFiltersKeepNonMatchingRequestsOutOfCounters)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("fc3", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

	rng_seed(&rng, 1);
	fault.every    = 2;
	fault.fire     = 1;
	fault.fc_count = 1;
	fault.fcs[0]   = 3;
	install(dev, &fault);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);
	for (u32 i = 0; i < 5; i++)
	{
		send(dev, &rng, 0, 4, 0, 1, resp, &d);
		ASSERT_EQ(!d.drop);
		ASSERT_EQ(d.custom_fired, 0);
	}
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(!d.drop);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);
}

TEST(CustomAddressRangeMatchesOverlappingReads)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	u8		write[] = { 0x06, 0x00, 0x02, 0x00, 0x01 };
	fault_decision_t d;
	fault_custom_t	fault = custom("range", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

	rng_seed(&rng, 1);
	fault.address_filter = true;
	fault.address_first  = 2;
	fault.address_last   = 3;
	install(dev, &fault);
	send(dev, &rng, 0, 3, 0, 2, resp, &d);
	ASSERT_EQ(!d.drop);
	send(dev, &rng, 0, 3, 1, 2, resp, &d);
	ASSERT_EQ(d.drop);
	send(dev, &rng, 0, 3, 3, 1, resp, &d);
	ASSERT_EQ(d.drop);
	modbus_handle_request(dev, &rng, 0, write, sizeof(write), resp, &d);
	ASSERT_EQ(d.drop);
	/* A request without an address range never matches a ranged fault. */
	{
		u8 diag[] = { 0x08, 0x00, 0x00, 0x12, 0x34 };

		modbus_handle_request(dev, &rng, 0, diag, sizeof(diag), resp, &d);
		ASSERT_EQ(!d.drop);
	}
}

TEST(CustomStaleStoresAndReplaysResponses)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	u16		value = 11;
	fault_decision_t d;
	fault_custom_t	fault = custom("stale", (fault_effect_t){ FAULT_EFFECT_STALE, 0, 0 });

	rng_seed(&rng, 1);
	fault.every = 2;
	fault.fire  = 1;
	install(dev, &fault);
	/* Fires without a cached response: the real one goes out. */
	send(dev, &rng, 0, 3, 0, 2, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(reg(resp, 0), 10);
	/* Does not fire: stored. */
	send(dev, &rng, 0, 3, 0, 2, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	ASSERT_SUCCESS(device_write(dev, SPACE_HOLDING, 0, 1, &value));
	/* Fires: the stored response replaces the real one. */
	ASSERT_EQ(send(dev, &rng, 0, 3, 0, 2, resp, &d), 6);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(reg(resp, 0), 10);
	ASSERT_EQ(reg(resp, 1), 20);
	/* Another key has nothing cached. */
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(reg(resp, 0), 11);
}

TEST(CustomStaleCacheIsClearedByRestartAndNeverAllocatesLater)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	u16		value = 99;
	fault_decision_t d;
	fault_custom_t	fault = custom("stale", (fault_effect_t){ FAULT_EFFECT_STALE, 0, 0 });
	fault_stale_cache_t* cache = NULL;

	rng_seed(&rng, 1);
	fault.every = 2;
	fault.fire  = 1;
	install(dev, &fault);
	cache = dev->custom_faults.faults[0].stale;
	ASSERT_EQ(cache != NULL);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(cache->entries[0].used);

	device_restart(dev, 100);
	ASSERT_EQ(!cache->entries[0].used);
	ASSERT_EQ(dev->custom_faults.faults[0].stale == cache);
	ASSERT_SUCCESS(device_write(dev, SPACE_HOLDING, 0, 1, &value));
	/* The trigger restarted too: this request fires with nothing cached. */
	send(dev, &rng, 100, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 1);
	ASSERT_EQ(reg(resp, 0), 99);
}

TEST(CustomStaleRoundRobinKeepsFourKeys)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("stale", (fault_effect_t){ FAULT_EFFECT_STALE, 0, 0 });

	rng_seed(&rng, 1);
	fault.every = 2;
	fault.fire  = 1;
	install(dev, &fault);
	/* Each pair is a firing request, then a non-firing one that stores its key. */
	for (u16 key = 0; key <= FAULT_STALE_ENTRIES; key++)
	{
		send(dev, &rng, 0, 3, 0, 1, resp, &d);
		ASSERT_EQ(d.custom_fired, 1);
		send(dev, &rng, 0, key < FAULT_STALE_ENTRIES ? 3 : 4, key < FAULT_STALE_ENTRIES ? key : 0,
		     1, resp, &d);
		ASSERT_EQ(d.custom_fired, 0);
	}
	{
		const fault_stale_cache_t*	cache = dev->custom_faults.faults[0].stale;
		u32				used = 0;
		bool				has_first = false;

		for (u32 i = 0; i < FAULT_STALE_ENTRIES; i++)
		{
			used += cache->entries[i].used;
			has_first = has_first || (cache->entries[i].fc == 3 && cache->entries[i].start == 0);
		}
		ASSERT_EQ(used, FAULT_STALE_ENTRIES);
		ASSERT_EQ(!has_first);
	}
}

TEST(CustomEffectsApplyInOrderAndCorruptSeesTheResult)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("combo", (fault_effect_t){ FAULT_EFFECT_SET, 0, 0x1111 });

	rng_seed(&rng, 1);
	fault.effect_count = 3;
	fault.effects[1]   = (fault_effect_t){ FAULT_EFFECT_SWAP, 0, 1 };
	fault.effects[2]   = (fault_effect_t){ FAULT_EFFECT_DELAY_MS, 5, 0 };
	dev->faults.by_kind[FAULT_CORRUPT] = (fault_t){ .corrupt_mode = FAULT_CORRUPT_REGISTER,
						       .percent = 100 };
	dev->faults.present |= FAULT_BIT(FAULT_CORRUPT);
	install(dev, &fault);
	ASSERT_EQ(send(dev, &rng, 0, 3, 0, 2, resp, &d), 6);
	/* set 0 -> 0x1111, swap 0/1 -> [20, 0x1111], then the register corruption flips byte 2. */
	ASSERT_EQ(reg(resp, 0), 20 ^ 0xFF00);
	ASSERT_EQ(reg(resp, 1), 0x1111);
	ASSERT_EQ(d.delay_ms, 5);
}

TEST(CustomEffectsLeaveExceptionsAndOtherFcsAlone)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("set", (fault_effect_t){ FAULT_EFFECT_SET, 0, 5 });

	rng_seed(&rng, 1);
	install(dev, &fault);
	/* Undefined address: the real exception stays. */
	ASSERT_EQ(send(dev, &rng, 0, 3, 100, 1, resp, &d), 2);
	ASSERT_EQ(resp[0], 0x83);
	ASSERT_EQ(resp[1], 2);
}

TEST(CustomScheduleTriggerFiresByStep)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	fault_custom_t	fault = custom("sched", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

	rng_seed(&rng, 1);
	fault.schedule_count = 1;
	fault.schedule[0]    = (fault_schedule_step_t){ .after_ms = 100, .count = 2 };
	install(dev, &fault);
	ASSERT_EQ(dev->custom_faults.faults[0].schedule_id != 0);
	send(dev, &rng, 99, 3, 0, 1, resp, &d);
	ASSERT_EQ(!d.drop);
	send(dev, &rng, 100, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);
	send(dev, &rng, 101, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);
	send(dev, &rng, 102, 3, 0, 1, resp, &d);
	ASSERT_EQ(!d.drop);
}

TEST(CustomCheckRejectsInvalidFaults)
{
	fault_custom_t	ok = custom("ok", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });
	fault_custom_t	bad;

	ASSERT_EQ(fault_custom_check(&ok) == NULL);

	bad = ok; bad.name[0] = '\0';
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; snprintf(bad.name, sizeof(bad.name), "bad name");
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; memset(bad.name, 'a', sizeof(bad.name));
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.percent = 101;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.every = 1;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.every = 65536;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.every = 3; bad.fire = 3;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.every = 3; bad.fire = 0;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.every = 3; bad.fire = 2;
	ASSERT_EQ(fault_custom_check(&bad) == NULL);
	bad = ok; bad.every = 3; bad.percent = 50;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.every = 3; bad.schedule_count = 1;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.schedule_count = FAULT_MAX_SCHEDULE_STEPS + 1;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.fc_count = FAULT_MAX_FCS + 1;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.fc_count = 1; bad.fcs[0] = 0;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.address_filter = true; bad.address_first = 5; bad.address_last = 4;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effect_count = 0;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effect_count = FAULT_MAX_EFFECTS + 1;
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_SWAP, 4, 4 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_SWAP, 4, 65536 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_SET, 65536, 1 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_SET, 1, 65536 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_DELAY_MS, 0, 0 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_DELAY_MS, 60001, 0 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_EXCEPTION, 0, 0 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_EXCEPTION, 9, 0 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_EXCEPTION, 12, 0 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_EXCEPTION, 11, 0 };
	ASSERT_EQ(fault_custom_check(&bad) == NULL);
	bad = ok; bad.effects[0] = (fault_effect_t){ FAULT_EFFECT_COUNT, 0, 0 };
	ASSERT_EQ(fault_custom_check(&bad) != NULL);
}

TEST(CustomInstallReplacesByNameFillsAndRemoves)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	rng_t		rng;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t d;
	char		name[8];
	fault_custom_t	a = custom("a", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

	rng_seed(&rng, 1);
	a.every = 2;
	a.fire  = 1;
	install(dev, &a);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);
	/* Replacing by name restarts the trigger progress. */
	a.fire = 1;
	install(dev, &a);
	ASSERT_EQ(dev->custom_faults.count, 1);
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.drop);

	for (u32 i = 1; i < FAULT_MAX_CUSTOM; i++)
	{
		fault_custom_t other = custom("x", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

		snprintf(name, sizeof(name), "f%u", i);
		snprintf(other.name, sizeof(other.name), "%s", name);
		install(dev, &other);
	}
	ASSERT_EQ(dev->custom_faults.count, FAULT_MAX_CUSTOM);
	{
		fault_custom_t extra = custom("extra", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

		ASSERT_EQ(!device_install_custom_fault(dev, &extra));
		/* A full table still replaces by name. */
		ASSERT_EQ(device_install_custom_fault(dev, &a));
	}
	ASSERT_EQ(device_remove_custom_fault(dev, "f1"));
	ASSERT_EQ(!device_remove_custom_fault(dev, "f1"));
	ASSERT_EQ(dev->custom_faults.count, FAULT_MAX_CUSTOM - 1);
	ASSERT_EQ(strcmp(dev->custom_faults.faults[1].name, "f2"), 0);
	ASSERT_EQ(device_remove_custom_fault(dev, "a"));
	ASSERT_EQ(device_remove_custom_fault(dev, "f2"));
	ASSERT_EQ(device_remove_custom_fault(dev, "f3"));
	send(dev, &rng, 0, 3, 0, 1, resp, &d);
	ASSERT_EQ(d.custom_fired, 0);
}

TEST(CustomRemoveKeepsStaleCacheForReuse)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev   = make_device(arena);
	fault_custom_t	stale = custom("stale", (fault_effect_t){ FAULT_EFFECT_STALE, 0, 0 });
	fault_custom_t	other = custom("other", (fault_effect_t){ FAULT_EFFECT_STALE, 0, 0 });
	fault_stale_cache_t* first = NULL;

	install(dev, &stale);
	first = dev->custom_faults.faults[0].stale;
	ASSERT_EQ(device_remove_custom_fault(dev, "stale"));
	install(dev, &other);
	ASSERT_EQ(dev->custom_faults.faults[0].stale == first);
}

TEST(CustomFaultsKeepBuiltInRngOrder)
{
	arena_t*	arena_a = ARENA_ALLOC();
	arena_t*	arena_b = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena_a);
	DEFER(ts_defer_arena_release, &arena_b);
	device_t*	plain = make_device(arena_a);
	device_t*	with  = make_device(arena_b);
	rng_t		rng_a;
	rng_t		rng_b;
	u8		resp[MODBUS_MAX_PDU];
	fault_decision_t da;
	fault_decision_t db;
	fault_custom_t	fault = custom("every", (fault_effect_t){ FAULT_EFFECT_SET, 0, 1 });

	rng_seed(&rng_a, 42);
	rng_seed(&rng_b, 42);
	for (u32 i = 0; i < 2; i++)
	{
		device_t* dev = i == 0 ? plain : with;

		dev->faults.by_kind[FAULT_DROP]  = (fault_t){ .percent = 50 };
		dev->faults.by_kind[FAULT_DELAY] = (fault_t){ .percent = 30, .delay_ms = 10 };
		dev->faults.present = FAULT_BIT(FAULT_DROP) | FAULT_BIT(FAULT_DELAY);
	}
	fault.every = 2;
	fault.fire  = 1;
	install(with, &fault);
	for (u32 i = 0; i < 64; i++)
	{
		send(plain, &rng_a, 0, 3, 0, 1, resp, &da);
		send(with, &rng_b, 0, 3, 0, 1, resp, &db);
		ASSERT_MSG(da.drop == db.drop && da.delay_ms == db.delay_ms, "request %u", i);
	}
	/* A percent custom fault draws after the built-ins: the first request is identical. */
	{
		device_t*	third = NULL;
		arena_t*	arena_c = ARENA_ALLOC();
		rng_t		rng_c;
		fault_custom_t	pct = custom("pct", (fault_effect_t){ FAULT_EFFECT_SET, 0, 1 });

		DEFER(ts_defer_arena_release, &arena_c);
		third = make_device(arena_c);
		third->faults = plain->faults;
		pct.percent = 50;
		install(third, &pct);
		rng_seed(&rng_a, 7);
		rng_seed(&rng_c, 7);
		plain->fault_runtime = (fault_runtime_t){ 0 };
		send(plain, &rng_a, 0, 3, 0, 1, resp, &da);
		send(third, &rng_c, 0, 3, 0, 1, resp, &db);
		ASSERT_EQ(da.drop == db.drop && da.delay_ms == db.delay_ms);
	}
}

TEST(CustomFiredIsCountedInObservability)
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
	fault_custom_t	fault = custom("drop", (fault_effect_t){ FAULT_EFFECT_DROP, 0, 0 });

	rng_seed(&rng, 1);
	install(dev, &fault);
	ASSERT_EQ(net_obs_init(&obs, "tcp", devs, 1, NULL, 0), 0);
	DEFER(obs_close, &obs);
	for (u32 i = 0; i < 3; i++)
	{
		u32 len = send(dev, &rng, 0, 3, 0, 1, resp, &d);

		net_obs_request(&obs, "peer", dev, dev->unit_id, 3, resp, len, &d);
	}
	ASSERT_EQ(obs.metrics.device[0].custom_faults, 3);
	ASSERT_EQ(net_obs_render_metrics(&obs, text, sizeof(text)) > 0);
	ASSERT_EQ(strstr(text, "mogbus_device_faults_total{unit=\"1\",kind=\"custom\"} 3") != NULL);
	ASSERT_EQ(strcmp(fault_effect_name(FAULT_EFFECT_DELAY_MS), "delay-ms"), 0);
	ASSERT_EQ(strcmp(fault_effect_name(FAULT_EFFECT_COUNT), ""), 0);
}
