/* The point watch (device/watch): what it reports, when, and that sampling is only the time update
 * of a read. Time is always passed in, so nothing here sleeps. */
#include "vtest.h"
#include "build_config.h"
#include "api/elk_internal.h"
#include "device/device.h"
#include "device/watch.h"
#include "modbus/pdu.h"
#include "elk.h"
#include "tests/tests_utils/test_support.h"
#include <math.h>
#include <string.h>
#if WITH_CONFIG
#include "tests/tests_utils/test_config.h"
#endif

TS_CONTEXT_PER_TEST(ts_ctx)

enum
{
	MAX_SEEN = 64,
};

/* What one poll reported: the point and its value, in call order. */
typedef struct
{
	u32		count;
	u32		limit;		/**< refuse changes past this many (0 = take all) */
	device_t*	dev[MAX_SEEN];
	u32		address[MAX_SEEN];
	space_kind_t	space[MAX_SEEN];
	watch_event_t	ev[MAX_SEEN];
} seen_t;

static bool
collect(void* user, const watch_event_t* event)
{
	seen_t*	seen = user;

	if (seen->limit != 0 &&
	    seen->count >= seen->limit)
		return false;
	if (seen->count >= MAX_SEEN)
		return true;
	seen->dev[seen->count] = event->dev;
	seen->space[seen->count] = event->point->space;
	seen->address[seen->count] = event->point->address;
	seen->ev[seen->count] = *event;
	seen->count++;
	return true;
}

static u32
poll_at(watch_t* w, u64 now_ms, seen_t* seen)
{
	memset(seen, 0, sizeof(*seen));
	return watch_poll(w, now_ms, collect, seen);
}

static bool
reported(const seen_t* seen, space_kind_t space, u32 address)
{
	for (u32 i = 0; i < seen->count; i++)
	{
		if (seen->space[i] == space &&
		    seen->address[i] == address)
			return true;
	}
	return false;
}

static point_t
point(space_kind_t space, u32 address, value_type_t type, f64 value)
{
	point_t	p = { 0 };

	p.space = space;
	p.address = address;
	p.type = type;
	p.kind = POINT_STATIC;
	p.static_value = value;
	return p;
}

static void
add(device_t* dev, point_t p)
{
	ASSERT_EQ(device_add_point(dev, &p), NULL);
}

static u32 g_point_calls;

static uint8_t
count_point(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)point;
	(void)user;
	(void)ctx;
	(void)device;
	(void)access;
	g_point_calls++;
	return 0;
}

TEST(WatchDoesNotCoverADeviceThatWasResetAtTheSameAddress)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	watch_t*	w;

	add(dev, point(SPACE_HOLDING, 0, VT_U16, 7));
	w = watch_new(arena, devs, 1);
	ASSERT(w != NULL);
	ASSERT(watch_covers(w, devs, 1));
	device_reset(dev, 0);		/* a removed device taken again: the same pointer, another device */
	add(dev, point(SPACE_HOLDING, 0, VT_U32, 9));
	ASSERT(!watch_covers(w, devs, 1));
}

TEST(WatchStartsOverForADeviceThatLostAPoint)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	point_t		first  = point(SPACE_HOLDING, 0, VT_U16, 7);
	point_t		second = point(SPACE_HOLDING, 1, VT_U16, 8);
	seen_t		seen;
	watch_t*	old;
	watch_t*	fresh;

	first.name  = "first";
	second.name = "second";
	add(dev, first);
	add(dev, second);
	old = watch_new(arena, devs, 1);
	ASSERT(old != NULL);
	ASSERT_EQ(poll_at(old, 1000, &seen), 2);

	ASSERT_EQ(device_remove_point(dev, "first"), NULL);
	ASSERT(!watch_covers(old, devs, 1));
	fresh = watch_new(arena, devs, 1);
	ASSERT(fresh != NULL);
	watch_carry(fresh, old);
	/* The remaining point moved to index 0: nothing of the old slots is carried, so it is reported again. */
	ASSERT_EQ(poll_at(fresh, 2000, &seen), 1);
	ASSERT(reported(&seen, SPACE_HOLDING, 1));
	ASSERT_EQ(poll_at(fresh, 3000, &seen), 0);
}

TEST(WatchFirstPollReportsEverythingThenNothing)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	seen_t		seen;
	watch_t*	w = NULL;

	add(dev, point(SPACE_HOLDING, 0, VT_U16, 7));
	add(dev, point(SPACE_COIL, 3, VT_BOOL, 1));
	add(dev, point(SPACE_INPUT, 10, VT_S32, -5));
	w = watch_new(arena, devs, 1);
	ASSERT(w != NULL);

	ASSERT_EQ(poll_at(w, 1000, &seen), 3);
	ASSERT_EQ(seen.ev[0].kind, WATCH_UINT);
	ASSERT_EQ(seen.ev[0].u, 7);
	ASSERT_EQ(seen.ev[1].kind, WATCH_BOOL);
	ASSERT(seen.ev[1].b);
	ASSERT_EQ(seen.ev[2].kind, WATCH_INT);
	ASSERT_EQ(seen.ev[2].i, -5);
	ASSERT_EQ(seen.space[2], SPACE_INPUT);
	ASSERT_EQ(seen.address[2], 10);
	ASSERT(seen.ev[2].dev == dev);

	ASSERT_EQ(poll_at(w, 2000, &seen), 0);

	watch_mark_all_changed(w);
	ASSERT_EQ(poll_at(w, 3000, &seen), 3);
	ASSERT_EQ(poll_at(w, 4000, &seen), 0);
}

TEST(WatchRefusedChangeStaysChangedAndResumesThere)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	a = device_new(arena, 0);
	device_t*	b = device_new(arena, 0);
	device_t*	devs[2] = { a, b };
	seen_t		seen;
	watch_t*	w = NULL;

	add(a, point(SPACE_HOLDING, 0, VT_U16, 1));
	add(a, point(SPACE_HOLDING, 1, VT_U16, 2));
	add(a, point(SPACE_HOLDING, 2, VT_U16, 3));
	add(b, point(SPACE_HOLDING, 0, VT_U16, 4));
	add(b, point(SPACE_HOLDING, 1, VT_U16, 5));
	w = watch_new(arena, devs, 2);
	ASSERT(w != NULL);

	/* Two taken, the third refused: the poll stops there. */
	memset(&seen, 0, sizeof(seen));
	seen.limit = 2;
	ASSERT_EQ(watch_poll(w, 1000, collect, &seen), 2);
	ASSERT_EQ(seen.ev[0].u, 1);
	ASSERT_EQ(seen.ev[1].u, 2);

	/* The next poll starts with the refused point and crosses into the second device. */
	memset(&seen, 0, sizeof(seen));
	seen.limit = 2;
	ASSERT_EQ(watch_poll(w, 1001, collect, &seen), 2);
	ASSERT_EQ(seen.ev[0].u, 3);
	ASSERT(seen.ev[0].dev == a);
	ASSERT_EQ(seen.ev[1].u, 4);
	ASSERT(seen.ev[1].dev == b);

	/* A change behind the resume position is reached after wrapping around. */
	{
		u16	v = 9;

		ASSERT(device_write(a, SPACE_HOLDING, 0, 1, &v));
	}
	ASSERT_EQ(poll_at(w, 1002, &seen), 2);
	ASSERT_EQ(seen.ev[0].u, 5);
	ASSERT(seen.ev[0].dev == b);
	ASSERT_EQ(seen.ev[1].u, 9);
	ASSERT(seen.ev[1].dev == a);

	ASSERT_EQ(poll_at(w, 1003, &seen), 0);
}

TEST(WatchEmptyListsAreFine)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	seen_t		seen;
	watch_t*	none = watch_new(arena, NULL, 0);
	watch_t*	empty = watch_new(arena, devs, 1);

	ASSERT(none != NULL && empty != NULL);
	ASSERT_EQ(poll_at(none, 0, &seen), 0);
	ASSERT_EQ(poll_at(empty, 0, &seen), 0);
}

TEST(WatchHostAndClientWritesReportOnlyThatPoint)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	seen_t		seen;
	u16		v = 99;
	u8		req[5] = { 6, 0, 1, 0, 42 };
	u8		resp[260];
	watch_t*	w = NULL;

	add(dev, point(SPACE_HOLDING, 0, VT_U16, 1));
	add(dev, point(SPACE_HOLDING, 1, VT_U16, 2));
	add(dev, point(SPACE_HOLDING, 2, VT_U16, 3));
	w = watch_new(arena, devs, 1);
	poll_at(w, 0, &seen);

	ASSERT(device_write(dev, SPACE_HOLDING, 2, 1, &v));
	ASSERT_EQ(poll_at(w, 1, &seen), 1);
	ASSERT_EQ(seen.address[0], 2);
	ASSERT_EQ(seen.ev[0].u, 99);

	modbus_handle_pdu(dev, 2, req, 5, resp);
	ASSERT_EQ(poll_at(w, 3, &seen), 1);
	ASSERT_EQ(seen.address[0], 1);
	ASSERT_EQ(seen.ev[0].u, 42);

	/* Writing the value it already has is no change. */
	ASSERT(device_write(dev, SPACE_HOLDING, 2, 1, &v));
	ASSERT_EQ(poll_at(w, 4, &seen), 0);
}

TEST(WatchTimedPointsChangeWithTimeAndNeedNoRead)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	seen_t		seen;
	point_t		ramp = point(SPACE_HOLDING, 0, VT_U16, 0);
	point_t		sine = point(SPACE_INPUT, 0, VT_F32, 0);
	point_t		clock = point(SPACE_INPUT, 10, VT_U32, 0);
	point_t		noise = point(SPACE_HOLDING, 5, VT_U16, 100);
	u16		value = 0;
	watch_t*	w = NULL;

	ramp.kind = POINT_RAMP;
	ramp.ramp = (ramp_params_t){ .from = 0, .to = 100, .step = 1, .every_ms = 1000, .mode = RAMP_WRAP };
	sine.kind = POINT_MODEL;
	sine.model = (model_t){ .shape = MODEL_SINE, .offset = 50, .amplitude = 40, .period_ms = 10000 };
	clock.kind = POINT_CLOCK;
	clock.clock_field = CLOCKF_UNIX;
	clock.clock_utc = true;
	noise.kind = POINT_MODEL;
	noise.model = (model_t){ .shape = MODEL_BASE, .noise = { .amplitude = 20, .every_ms = 500 } };
	add(dev, ramp);
	add(dev, sine);
	add(dev, clock);
	add(dev, noise);
	dev->wall_fixed_ms = 1000000;
	w = watch_new(arena, devs, 1);

	ASSERT_EQ(poll_at(w, 0, &seen), 4);

	/* Same time, same values. */
	ASSERT_EQ(poll_at(w, 0, &seen), 0);

	/* The ramp moves every second and the sine every instant; the clock only when the wall clock does. */
	poll_at(w, 1000, &seen);
	ASSERT(reported(&seen, SPACE_HOLDING, 0));
	ASSERT(reported(&seen, SPACE_INPUT, 0));
	ASSERT(!reported(&seen, SPACE_INPUT, 10));

	dev->wall_fixed_ms = 1002000;
	poll_at(w, 1000, &seen);
	ASSERT(reported(&seen, SPACE_INPUT, 10));
	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(seen.ev[0].kind, WATCH_UINT);
	ASSERT_EQ(seen.ev[0].u, 1002);

	/* The noise has a new sample every 500 ms. */
	poll_at(w, 1500, &seen);
	ASSERT(reported(&seen, SPACE_HOLDING, 5));

	/* What the watch saw of the ramp at 5 s is what a read at that time returns. */
	poll_at(w, 5000, &seen);
	ASSERT(reported(&seen, SPACE_HOLDING, 0));
	ASSERT_EQ(device_read(dev, SPACE_HOLDING, 0, 1, &value));
	ASSERT_EQ(value, 5);
	for (u32 i = 0; i < seen.count; i++)
	{
		if (seen.space[i] == SPACE_HOLDING &&
		    seen.address[i] == 0)
			ASSERT_EQ(seen.ev[i].u, 5);
	}
}

TEST(WatchSamplingRunsNoPointCallbacksAndCountsNothing)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev;
	device_t*	devs[1];
	seen_t		seen;
	point_t		ramp = point(SPACE_HOLDING, 0, VT_U16, 0);
	u16		v = 5;
	watch_t*	w = NULL;

	ramp.name = "p0";
	ramp.kind = POINT_RAMP;
	ramp.ramp = (ramp_params_t){ .from = 0, .to = 100, .step = 1, .every_ms = 10, .mode = RAMP_WRAP };
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_options_t){ .name = "w", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	dev     = find_device_named(ts_ctx, "w");
	devs[0] = dev;
	add(dev, ramp);
	{
		point_t	second = point(SPACE_HOLDING, 1, VT_U16, 0);

		second.name = "p1";
		add(dev, second);
	}
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, "p0", ELK_HOOK_BEFORE_READ, count_point, NULL), ELK_OK);
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, "p1", ELK_HOOK_BEFORE_READ, count_point, NULL), ELK_OK);
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, "p0", ELK_HOOK_AFTER_WRITE, count_point, NULL), ELK_OK);
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, "p1", ELK_HOOK_AFTER_WRITE, count_point, NULL), ELK_OK);
	w = watch_new(arena, devs, 1);
	g_point_calls = 0;

	for (u64 t = 0; t < 500; t += 10)
		poll_at(w, t, &seen);
	ASSERT(device_write(dev, SPACE_HOLDING, 1, 1, &v));
	poll_at(w, 500, &seen);

	/* Sampling and host writes are neither client reads nor client writes. */
	ASSERT_EQ(g_point_calls, 0);
	ASSERT_EQ(dev->message_count, 0);
	ASSERT_EQ(dev->com_event_count, 0);
	ASSERT_EQ(dev->diag_exception_count, 0);
	ASSERT_EQ(dev->diag_comm_error_count, 0);
}

TEST(WatchStringsAndMultiRegisterValuesCompareWhole)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	dev = device_new(arena, 0);
	device_t*	devs[1] = { dev };
	seen_t		seen;
	point_t		str = point(SPACE_HOLDING, 0, VT_STRING, 0);
	point_t		flt = point(SPACE_HOLDING, 10, VT_F32, 1.5);
	point_t		u64p = point(SPACE_HOLDING, 20, VT_U64, 0);
	point_t		little = point(SPACE_HOLDING, 30, VT_S32, -2);
	u16		regs[4] = { 0 };
	u16		fw[4] = { 0 };
	watch_t*	w = NULL;

	str.length = 3;
	str.text = "abcde";
	u64p.static_exact = true;
	u64p.static_raw = 0x0123456789abcdefull;
	little.order = WORDS_LOW_FIRST;
	little.byte_order = BYTES_LITTLE;
	add(dev, str);
	add(dev, flt);
	add(dev, u64p);
	add(dev, little);
	w = watch_new(arena, devs, 1);

	ASSERT_EQ(poll_at(w, 0, &seen), 4);
	ASSERT_EQ(seen.ev[0].kind, WATCH_TEXT);
	ASSERT_MSG(strcmp(seen.ev[0].text, "abcde") == 0, "text '%s'", seen.ev[0].text);
	ASSERT_EQ(seen.ev[1].kind, WATCH_FLOAT);
	ASSERT(seen.ev[1].f == 1.5);
	ASSERT_EQ(seen.ev[2].u, 0x0123456789abcdefull);
	ASSERT_EQ(seen.ev[3].i, -2);

	/* Only the last register of the string differs. */
	ASSERT(device_set_string(dev, SPACE_HOLDING, 0, "abcdX"));
	ASSERT_EQ(poll_at(w, 1, &seen), 1);
	ASSERT_MSG(strcmp(seen.ev[0].text, "abcdX") == 0, "text '%s'", seen.ev[0].text);

	/* Only the second register of the float differs (fraction bits). */
	encode_value(VT_F32, WORDS_HIGH_FIRST, BYTES_BIG, 1.5000001, fw);
	ASSERT(device_write(dev, SPACE_HOLDING, 10, 2, fw));
	ASSERT_EQ(poll_at(w, 2, &seen), 1);
	ASSERT(seen.ev[0].f != 1.5);

	/* Only the least significant register of the u64 differs. */
	ASSERT(device_read(dev, SPACE_HOLDING, 20, 4, regs));
	regs[3] ^= 1;
	ASSERT(device_write(dev, SPACE_HOLDING, 20, 4, regs));
	ASSERT_EQ(poll_at(w, 3, &seen), 1);
	ASSERT_EQ(seen.ev[0].u, 0x0123456789abcdeeull);
	ASSERT_EQ(poll_at(w, 4, &seen), 0);
}

TEST(WatchSeveralDevices)
{
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	device_t*	a = device_new(arena, 0);
	device_t*	b = device_new(arena, 0);
	device_t*	devs[2] = { a, b };
	seen_t		seen;
	u16		v = 8;
	watch_t*	w = NULL;

	a->unit_id = 1;
	b->unit_id = 2;
	add(a, point(SPACE_HOLDING, 0, VT_U16, 1));
	add(b, point(SPACE_HOLDING, 0, VT_U16, 1));
	add(b, point(SPACE_COIL, 0, VT_BOOL, 0));
	w = watch_new(arena, devs, 2);

	ASSERT_EQ(poll_at(w, 0, &seen), 3);
	ASSERT(seen.dev[0] == a);
	ASSERT(seen.dev[1] == b);
	ASSERT(seen.dev[2] == b);

	ASSERT(device_write(b, SPACE_HOLDING, 0, 1, &v));
	ASSERT_EQ(poll_at(w, 1, &seen), 1);
	ASSERT(seen.dev[0] == b);
	ASSERT_EQ(seen.ev[0].index, 0);
	ASSERT_EQ(seen.ev[0].u, 8);
}

#if WITH_CONFIG
TEST(WatchRunsNoPointActions)
{
	ts_loaded_t	c;
	char		e[1024] = "";
	device_t*	devs[1];
	seen_t		seen;
	u16		value = 0;
	u8		req[5] = { 3, 0, 0, 0, 1 };
	u8		resp[260];
	arena_t*	arena = ARENA_ALLOC();
	DEFER(ts_defer_arena_release, &arena);
	watch_t*	w = NULL;
	bool		ok = false;

	ok = ts_load_devices(
		"(endpoint \"ep\" (transport tcp) (port 15021))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) (static 0) (on-read (set! self (+ self 1)))))", &c, e, sizeof(e));
	ASSERT_MSG(ok, "config: %s", e);
	devs[0] = c.devices[0];
	w = watch_new(arena, devs, 1);

	ASSERT_EQ(poll_at(w, 0, &seen), 1);
	for (u64 t = 1; t < 20; t++)
		ASSERT_EQ(poll_at(w, t, &seen), 0);
	ASSERT(device_read(devs[0], SPACE_HOLDING, 0, 1, &value));
	ASSERT_EQ(value, 0);

	/* A client read does run it, and the watch then sees the result. */
	modbus_handle_pdu(devs[0], 30, req, 5, resp);
	ASSERT_EQ(poll_at(w, 31, &seen), 1);
	ASSERT_EQ(seen.ev[0].u, 1);
}
#endif
