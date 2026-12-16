#include "vtest.h"
#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#include "config/config.h"
#include "device/action.h"
#include "modbus/pdu.h"
#include "elk.h"
#include "net/net_obs.h"
#include "proto/proto_control.h"
#include "proto/proto_obs.h"
#include "os/os_socket.h"
#include "vlib/macros.h"
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static net_obs_modbus_t g_modbus;	/* the protocol section of the test's obs, as the server owns it */

static s32
obs_init(net_obs_t* obs, const char* transport, device_t** devs, u32 count, const char* bind, u16 port)
{
	s32 rc = net_obs_init(obs, transport, bind, port);

	net_obs_modbus_attach(obs, &g_modbus, devs, count);
	return rc;
}

static device_t*
load_device(const char* text)
{
	ts_loaded_t	c;
	char		e[1024] = "";
	bool		ok = false;

	ok = ts_load_devices(text, &c, e, sizeof(e));
	ASSERT_MSG(ok, "config failed to load: %s -- got: %s", text, e);
	return c.devices[0];
}

#define EXPECT_ERROR(text, fragment)							\
	do {										\
		config_t	c = { 0 };						\
		char		e[1024] = "";						\
		ASSERT_FAILURE(ts_load_config_text((text), &c, e, sizeof(e)));			\
		ASSERT_MSG(strstr(e, (fragment)) != NULL, "wanted '%s' in: %s",	\
			   (fragment), e);						\
	} while (0)

#define SERVER "(endpoint \"ep\" (transport tcp) (port 15021))\n"

/* Sends one request; returns the response length. */
static u32
request(device_t* dev, u64 now_ms, const u8* req, u32 len, u8* resp)
{
	return modbus_handle_pdu(dev, now_ms, req, len, resp);
}

/* FC `fc` read of `qty` items at `address`; returns 0 and the first value, or the exception code. */
static u8
read_first(device_t* dev, u64 now_ms, u8 fc, u16 address, u16 qty, u16* value)
{
	u8	req[5] = { fc, (u8)(address >> 8), (u8)address, (u8)(qty >> 8), (u8)qty };
	u8	resp[260];

	request(dev, now_ms, req, 5, resp);
	if (resp[0] & 0x80)
		return resp[1];
	if (value)
		*value = fc <= 2 ? (u16)(resp[2] & 1) : (u16)((resp[2] << 8) | resp[3]);
	return 0;
}

static u8
write_single(device_t* dev, u64 now_ms, u8 fc, u16 address, u16 value)
{
	u8	req[5] = { fc, (u8)(address >> 8), (u8)address, (u8)(value >> 8), (u8)value };
	u8	resp[260];

	request(dev, now_ms, req, 5, resp);
	return (resp[0] & 0x80) ? resp[1] : 0;
}

static u16
host_u16(device_t* dev, space_kind_t space, u32 address)
{
	u16 v = 0;

	ASSERT_SUCCESS(device_read(dev, space, address, 1, &v));
	return v;
}

#define COUNTER_ACTION \
	"(define-action \"counter\"\n" \
	"  (param step 1)\n" \
	"  (param limit 65535)\n" \
	"  (var n 0)\n" \
	"  (set! n (if (>= (+ n step) limit) 0 (+ n step)))\n" \
	"  (set! self n))\n"

TEST(ActionOnReadCounterRunsOncePerRead)
{
	device_t*	dev = load_device(SERVER COUNTER_ACTION
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (counter (step 5)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-read (counter (limit 3)))))");
	u16		value = 0;

	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, &value) == 0 && value == 5);
	ASSERT_SUCCESS(read_first(dev, 1001, 3, 0, 1, &value) == 0 && value == 10);
	ASSERT_SUCCESS(read_first(dev, 1002, 3, 0, 1, &value) == 0 && value == 15);
	/* Each use is its own instance with its own params: limit 3 wraps. */
	ASSERT_SUCCESS(read_first(dev, 1003, 3, 1, 1, &value) == 0 && value == 1);
	ASSERT_SUCCESS(read_first(dev, 1004, 3, 1, 1, &value) == 0 && value == 2);
	ASSERT_SUCCESS(read_first(dev, 1005, 3, 1, 1, &value) == 0 && value == 0);
	/* The point froze like after a client write, and no machine owns it. */
	ASSERT_EQ(dev->points[device_find_point(dev, SPACE_HOLDING, 0)].kind, POINT_STATIC);
}

TEST(ActionInlineBodyAndAddressOrder)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (var c 0) (set! c (+ c 1)) (set! self c))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-read (set! self (* 2 (holding 0))))))");
	u8		req[5] = { 3, 0, 0, 0, 2 };
	u8		resp[260];

	/* Address order: holding 0 runs first, so holding 1 sees the new value. */
	request(dev, 1000, req, 5, resp);
	ASSERT_EQ(resp[1] == 4 && resp[3] == 1 && resp[5] == 2);
	request(dev, 1001, req, 5, resp);
	ASSERT_EQ(resp[3] == 2 && resp[5] == 4);
	/* Reading only the second point never runs the first action. */
	ASSERT_SUCCESS(read_first(dev, 1002, 3, 1, 1, NULL) == 0);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 2);
}

TEST(ActionOnReadOnDiscreteAndCoilFunctionCodes)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"discrete-0\" (id (modbus (discrete 0))) readable (static #f) (on-read (set! self (not self)))) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f) (on-read (set! self (not self)))) (point \"input-0\" (id (modbus (input 0))) readable (static 0) (on-read (set! self (+ self 3)))))");
	u16		value = 0;

	ASSERT_SUCCESS(read_first(dev, 1000, 2, 0, 1, &value) == 0 && value == 1);
	ASSERT_SUCCESS(read_first(dev, 1001, 2, 0, 1, &value) == 0 && value == 0);
	ASSERT_SUCCESS(read_first(dev, 1002, 1, 0, 1, &value) == 0 && value == 1);
	ASSERT_SUCCESS(read_first(dev, 1003, 4, 0, 1, &value) == 0 && value == 3);
	ASSERT_SUCCESS(read_first(dev, 1004, 4, 0, 1, &value) == 0 && value == 6);
}

TEST(ActionOnReadRunsOnReadWriteMultipleRegistersReadHalf)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (+ self 1)))) (point \"holding-10\" (id (modbus (holding 10))) readable writable (static 0)))");
	/* FC 17: read 1 register at 0, write 1 register of 0x0007 at 10. */
	u8		req[12] = { 0x17, 0, 0, 0, 1, 0, 10, 0, 1, 2, 0, 7 };
	u8		resp[260];

	request(dev, 1000, req, 12, resp);
	ASSERT_EQ(resp[0] == 0x17 && resp[1] == 2 && resp[3] == 1);
	request(dev, 1001, req, 12, resp);
	ASSERT_EQ(resp[3], 2);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 10), 7);
}

TEST(ActionOnReadRunsInUserDefinedRegistersAction)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (+ self 1)))) (function \"fc\" (id (modbus 65)) (on (modbus \"\") (registers holding 0 1))))");
	u8		req[1] = { 0x41 };
	u8		resp[260];

	request(dev, 1000, req, 1, resp);
	ASSERT_EQ(resp[0] == 0x41 && resp[1] == 2 && resp[3] == 1);
	request(dev, 1001, req, 1, resp);
	ASSERT_EQ(resp[3], 2);
}

#define STATEMENT_DEVICE \
	"(device \"dev-1\" (id (modbus 1))" \
	" (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0))" \
	" (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0))" \
	" (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f))"

TEST(FunctionStatementsRunBeforeTheResponse)
{
	device_t*	dev = load_device(SERVER STATEMENT_DEVICE
		" (function \"vendor\" (id (modbus 65))"
		"  (on (modbus \"01\") (set! (holding 0) 5) (set! (coil 0) #t) (registers holding 0 1))"
		"  (on (modbus \"02\") (set! (holding 1) (+ (holding 1) 1)) (reply \"AA\"))"
		"  (on (modbus \"\") (echo))))");
	u8		a[2] = { 0x41, 0x01 };
	u8		b[2] = { 0x41, 0x02 };
	u8		c[2] = { 0x41, 0x09 };
	u8		resp[260];

	/* The statements ran first: the reply reads the value they wrote. */
	ASSERT_EQ(request(dev, 1000, a, 2, resp), 4);
	ASSERT_EQ(resp[3], 5);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 5);
	ASSERT_EQ(host_u16(dev, SPACE_COIL, 0), 1);
	/* A case without statements and a case that does not match run none. */
	ASSERT_EQ(request(dev, 1001, c, 2, resp), 2);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 1), 0);
	ASSERT_EQ(request(dev, 1002, b, 2, resp), 2);
	ASSERT_EQ(resp[1], 0xAA);
	ASSERT_EQ(request(dev, 1003, b, 2, resp), 2);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 1), 2);
}

TEST(FunctionStatementsFailureAnswersException04)
{
	device_t*	dev = load_device(SERVER STATEMENT_DEVICE
		" (function \"vendor\" (id (modbus 65))"
		"  (on (modbus \"\") (set! (holding 0) 7) (set! (holding 1) (/ 1 0)) (reply \"AA\"))))");
	u8		req[1] = { 0x41 };
	u8		resp[260];

	ASSERT_EQ(request(dev, 1000, req, 1, resp), 2);
	ASSERT_EQ(resp[0], 0xC1);
	ASSERT_EQ(resp[1], 4);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 7);
}

TEST(FunctionStatementsReplyAfterSilentAndExceptionActions)
{
	device_t*	dev = load_device(SERVER STATEMENT_DEVICE
		" (function \"vendor\" (id (modbus 65))"
		"  (on (modbus \"01\") (set! (holding 0) 1) (no-response))"
		"  (on (modbus \"02\") (set! (holding 0) 2) (exception 6))))");
	u8		a[2] = { 0x41, 0x01 };
	u8		b[2] = { 0x41, 0x02 };
	u8		resp[260];

	ASSERT_EQ(request(dev, 1000, a, 2, resp), 0);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 1);
	ASSERT_EQ(request(dev, 1001, b, 2, resp), 2);
	ASSERT_EQ(resp[1], 6);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 2);
}

TEST(FunctionStatementErrors)
{
	/* A statement may only come after the selector, and each case still needs its response. */
	EXPECT_ERROR(SERVER STATEMENT_DEVICE " (function \"v\" (id (modbus 65)) (on (set! (holding 0) 1) (modbus \"\") (echo))))",
		     "expected a selector such as (modbus");
	EXPECT_ERROR(SERVER STATEMENT_DEVICE " (function \"v\" (id (modbus 65)) (on (modbus \"\") (echo) (echo))))",
		     "the response (echo ...) must be the last form of the case");
	EXPECT_ERROR(SERVER STATEMENT_DEVICE " (function \"v\" (id (modbus 65)) (on (modbus \"\") (set! (holding 9) 1) (echo))))",
		     "function 'v' case 1");
	EXPECT_ERROR(SERVER STATEMENT_DEVICE " (function \"v\" (id (modbus 65)) (on (modbus \"\") (set! self 1) (echo))))",
		     "function 'v' case 1");
	EXPECT_ERROR(SERVER STATEMENT_DEVICE " (function \"v\" (id (modbus 65)) (on (modbus \"\") (set! (holding 0) \"x\") (echo))))",
		     "function 'v' case 1");
}

TEST(FunctionStatementsCannotSetAMachineDrivenPoint)
{
	EXPECT_ERROR(SERVER
		"(device \"dev-1\" (id (modbus 1))"
		" (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0))"
		" (machine m (initial s) (state s (on-tick (set! (holding 0) 1))))"
		" (function \"v\" (id (modbus 65)) (on (modbus \"\") (set! (holding 0) 2) (echo))))",
		"is driven by a machine");
}

TEST(ActionWideAndSecondRegisterOverlapRunOncePerRequest)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (type u32) (static 0) (on-read (set! self (+ self 1)))))");
	u8		req[5] = { 3, 0, 0, 0, 2 };
	u8		resp[260];

	request(dev, 1000, req, 5, resp);
	ASSERT_EQ(resp[1] == 4 && resp[5] == 1);
	request(dev, 1001, req, 5, resp);
	ASSERT_EQ(resp[5], 2);
	/* A read of the second register alone still covers the point. */
	req[2] = 1;
	req[4] = 1;
	request(dev, 1002, req, 5, resp);
	ASSERT_EQ(resp[1] == 2 && resp[3] == 3);
}

static u8
veto(void* user, device_t* dev, const device_access_t* access)
{
	(void)user;
	(void)dev;
	(void)access;
	return 2;
}

TEST(ActionAccessHookVetoStopsActions)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (+ self 1)))))");
	u16		value = 0;

	dev->access_fn = veto;
	ASSERT_EQ(read_first(dev, 1000, 3, 0, 1, &value), 2);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 0);
	dev->access_fn = NULL;
	ASSERT_SUCCESS(read_first(dev, 1001, 3, 0, 1, &value) == 0 && value == 1);
}

/* The point callback (elk_point_set_on_read) of the tests below appends its user string here, so the
 * order against the point's config on-read actions is visible. */
static char g_point_log[32];

static uint8_t
note_point(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)point;
	(void)ctx;
	(void)device;
	(void)access;

	u32 used = (u32)strlen(g_point_log);

	snprintf(g_point_log + used, sizeof(g_point_log) - used, "%s", (const char*)user);
	return 0;
}

TEST(ActionPointOnReadRunsBeforeThePointAction)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (+ self 1)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-read (set! self (/ 1 0)))))");
	u16		value = 0;

	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, note_point, "c"), ELK_OK);
	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, &value) == 0 && value == 1);
	ASSERT_MSG(strcmp(g_point_log, "c") == 0, "the callback ran before the action: %s", g_point_log);

	/* The callback cannot veto the request: point 0 runs, then point 1's callback runs and its
	 * failing action still answers exception 04 after it. */
	g_point_log[0] = '\0';
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 1), ELK_HOOK_BEFORE_READ, note_point, "d"), ELK_OK);
	ASSERT_EQ(read_first(dev, 1001, 3, 0, 2, NULL), 4);
	ASSERT_MSG(strcmp(g_point_log, "cd") == 0, "the callbacks ran in address order: %s", g_point_log);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 2);

	/* fn NULL removes a callback; the read of the point answers normally without it. */
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 1), ELK_HOOK_BEFORE_READ, NULL, NULL), ELK_OK);
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, NULL, NULL), ELK_OK);
	g_point_log[0] = '\0';
	ASSERT_SUCCESS(read_first(dev, 1002, 3, 0, 1, NULL) == 0);
	ASSERT_EQ(g_point_log[0], '\0');
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, "no-such-point", ELK_HOOK_BEFORE_READ, note_point, "c"),
		  ELK_ERR_INVALID);
}

/* Removing a callback keeps its holder for the next install, so replacing callbacks all day does
 * not grow the device's arena (arena memory is never freed). */
TEST(ActionPointCallbackReinstallDoesNotGrowTheArena)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))");
	u32		pos;

	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, note_point, "a"), ELK_OK);
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, NULL, NULL), ELK_OK);
	pos = arena_pos(dev->arena);
	for (u32 i = 0; i < 1000; i++)
	{
		ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, note_point, "b"), ELK_OK);
		ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, NULL, NULL), ELK_OK);
	}
	ASSERT_EQ(arena_pos(dev->arena), pos);
	g_point_log[0] = '\0';
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, note_point, "c"), ELK_OK);
	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, NULL) == 0);
	ASSERT_MSG(strcmp(g_point_log, "c") == 0, "the reinstalled callback runs: %s", g_point_log);
}

TEST(ActionHostAccessNeverRunsActions)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (+ self 1)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (set! (holding 2) 9))) (point \"holding-2\" (id (modbus (holding 2))) readable writable (static 0)))");
	u16		w = 5;
	val_t		v = { 0 };

	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), ELK_HOOK_BEFORE_READ, note_point, "c"), ELK_OK);
	ASSERT_EQ(ts_set_hook(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 1), ELK_HOOK_AFTER_WRITE, note_point, "c"), ELK_OK);
	g_point_log[0] = '\0';
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 0);
	ASSERT_SUCCESS(device_get_point(dev, SPACE_HOLDING, 0, &v));
	ASSERT_EQ(v.n, 0);
	ASSERT_SUCCESS(device_write(dev, SPACE_HOLDING, 1, 1, &w));
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 2), 0);
	/* Neither did the point callbacks: host reads and host writes never run them. */
	ASSERT_EQ(g_point_log[0], '\0');
}

TEST(ActionOnWriteRunsAfterClientWrite)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 5)) (point \"coil-3\" (id (modbus (coil 3))) readable writable (static #f) (on-write (when self (set! (holding 0) 0)))))");

	ASSERT_EQ(write_single(dev, 1000, 5, 3, 0x0000), 0);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 5);
	ASSERT_EQ(write_single(dev, 1001, 5, 3, 0xFF00), 0);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 0);
}

TEST(ActionOnWriteDoesNotChainOrRecurse)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-write (set! self (+ self 1)) (set! (holding 1) 7))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (set! (holding 2) 9))) (point \"holding-2\" (id (modbus (holding 2))) readable writable (static 0)))");

	ASSERT_EQ(write_single(dev, 1000, 6, 0, 10), 0);
	/* self was stored (10) and then incremented once by the action; holding 1's action did not run. */
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 11);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 1), 7);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 2), 0);
}

TEST(ActionFailureAnswersException04)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (/ 1 0)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (set! self (/ 1 0)))) (point \"holding-2\" (id (modbus (holding 2))) readable writable (static 3)))");

	ASSERT_EQ(read_first(dev, 1000, 3, 0, 1, NULL), 4);
	ASSERT_EQ(read_first(dev, 1001, 3, 2, 1, NULL), 0);
	/* The write stays applied, the answer is exception 04. */
	ASSERT_EQ(write_single(dev, 1002, 6, 1, 8), 4);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 1), 8);
}

TEST(ActionRangeFailureAnswersException04)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (bit-and 0.5 1)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-read (set! self (bit-and 6 3)))))");

	ASSERT_EQ(read_first(dev, 1000, 3, 0, 1, NULL), 4);
	ASSERT_EQ(read_first(dev, 1001, 3, 1, 1, NULL), 0);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 1), 2);
}

TEST(ActionNowAndElapsedMs)
{
	device_t*	dev = load_device(SERVER
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self (elapsed-ms)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-read (set! self (- (now-ms) 1000)))))");
	u16		value = 0;

	ASSERT_SUCCESS(read_first(dev, 5000, 3, 0, 1, &value) == 0 && value == 0);
	ASSERT_SUCCESS(read_first(dev, 5250, 3, 0, 1, &value) == 0 && value == 250);
	ASSERT_SUCCESS(read_first(dev, 5300, 3, 1, 1, &value) == 0 && value == 4300);
}

TEST(ActionRestartResetsVarsKeepsParams)
{
	device_t*	dev = load_device(SERVER COUNTER_ACTION
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (counter (step 2)))))");
	u16		value = 0;
	val_t		step = { .type = VAL_NUM, .n = 7 };
	val_t		got = { 0 };

	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, &value) == 0 && value == 2);
	ASSERT_SUCCESS(device_action_param_set(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "step", &step));
	ASSERT_SUCCESS(read_first(dev, 1001, 3, 0, 1, &value) == 0 && value == 9);
	device_restart(dev, 2000);
	ASSERT_SUCCESS(device_action_param_get(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "step", &got));
	ASSERT_EQ(got.n, 7);
	/* var n went back to 0 and the point to its configured value; the param stayed 7. */
	ASSERT_SUCCESS(read_first(dev, 2001, 3, 0, 1, &value) == 0 && value == 7);
}

TEST(ActionParamGetSetRules)
{
	device_t*	dev = load_device(SERVER
		"(define-action \"gate\" (param on #t) (param level 1.5) (set! self (if on level 0)))(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (gate (level 4)))))");
	val_t		v = { 0 };
	val_t		flag = { .type = VAL_BOOL, .b = false };
	val_t		num = { .type = VAL_NUM, .n = 2 };
	const action_instance_t* inst = device_action_at(dev, 0);

	ASSERT_SUCCESS(inst != NULL && device_action_at(dev, 1) == NULL);
	ASSERT_EQ(inst->param_count == 2 && inst->var_count == 2);
	ASSERT_EQ(strcmp(inst->name, "gate") == 0 && strcmp(inst->defs[0].name, "on") == 0);
	ASSERT_SUCCESS(device_action_param_get(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "level", &v));
	ASSERT_EQ(v.type == VAL_NUM && v.n == 4);
	ASSERT_SUCCESS(device_action_param_get(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "on", &v));
	ASSERT_EQ(v.type == VAL_BOOL && v.b);
	ASSERT_FAILURE(device_action_param_get(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "nope", &v));
	ASSERT_FAILURE(device_action_param_get(dev, SPACE_HOLDING, 0, ACTION_ON_WRITE, "on", &v));
	ASSERT_FAILURE(device_action_param_get(dev, SPACE_HOLDING, 1, ACTION_ON_READ, "on", &v));
	ASSERT_FAILURE(device_action_param_set(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "on", &num));
	ASSERT_SUCCESS(device_action_param_set(dev, SPACE_HOLDING, 0, ACTION_ON_READ, "on", &flag));
	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, NULL) == 0);
	ASSERT_EQ(host_u16(dev, SPACE_HOLDING, 0), 0);
}

TEST(ActionConfigErrors)
{
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (nothing))))",
		     "unknown action nothing");
	EXPECT_ERROR(SERVER COUNTER_ACTION "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read counter)))",
		     "counter is a defined action; call it as a form: (counter)");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read 42)))",
		     "expected a defined action like (counter (step 5)) or statements like (set! self 1), got 42");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (set! self 1) 42)))",
		     "expected a statement like (set! self 1)");
	EXPECT_ERROR(SERVER "(define-action \"a\" 42)(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))",
		     "expected a statement like (set! self 1); param and var must come first");
	EXPECT_ERROR(SERVER COUNTER_ACTION "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (counter (nope 1)))))",
		     "unknown param 'nope' for action 'counter'");
	EXPECT_ERROR(SERVER COUNTER_ACTION "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (counter (step #t)))))",
		     "param 'step' takes a number");
	EXPECT_ERROR(SERVER COUNTER_ACTION "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (counter (step 1) (step 2)))))",
		     "given more than once");
	EXPECT_ERROR(SERVER "(define-action \"a\" (param p 1) (set! p 2) (set! self 1))(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (a))))",
		     "a param is read-only");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (param p 1) (set! self p))))",
		     "param is only valid in define-action");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (count 2) (on-read (set! self 1))))",
		     "on-read needs a single point");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (type string) (length 2) (static \"ab\") (on-read (set! self 1))))",
		     "not valid on a string point");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"input-0\" (id (modbus (input 0))) readable (on-write (set! self 1))))",
		     "on-write is only valid on a writable point");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable (on-write (set! self 1))))",
		     "on-write is only valid on a writable point");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read)))", "on-read needs a body");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (set! self 1)) (on-read (set! self 2))))",
		     "more than once");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (set! (holding 9) 1))))",
		     "set! target must name the first address of a configured point");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (set! self (holding 9)))))",
		     "point read must name the first address of a configured point");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (set! self (holding 1)))) (point \"holding-1\" (id (modbus (holding 1))) readable writable (type string) (length 1)))",
		     "a string point has no number to read or write");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (set! self #t))))",
		     "assignment value has the wrong type");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (set! self 1))) (machine m (initial s) (state s (on-tick (set! (holding 0) (+ self 1))))))",
		     "self is only valid in point actions");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable) (point \"holding-1\" (id (modbus (holding 1))) readable writable (on-read (set! (holding 0) 1))) (machine m (initial s) (state s (on-tick (set! (holding 0) 2)))))",
		     "is driven by a machine");
}

TEST(ActionDefineErrors)
{
	EXPECT_ERROR(SERVER "(define-action \"Bad\" (set! self 1))", "bad action name");
	EXPECT_ERROR(SERVER "(define-action \"min\" (set! self 1))", "bad action name");
	EXPECT_ERROR(SERVER "(define-action \"self\" (set! self 1))", "bad action name");
	EXPECT_ERROR(SERVER "(define-action \"when\" (set! self 1))", "bad action name");
	EXPECT_ERROR(SERVER "(define-action \"a\" (set! self 1)) (define-action \"a\" (set! self 2))",
		     "defined more than once");
	EXPECT_ERROR(SERVER "(define-action \"a\" (param p 1))", "at least one statement");
	EXPECT_ERROR(SERVER "(define-action \"a\" (var v 0) (param p 1) (set! v 1))", "param must precede var");
	EXPECT_ERROR(SERVER "(define-action \"a\" (set! self 1) (var v 0))", "param and var must come first");
	EXPECT_ERROR(SERVER "(define-action \"a\" (param self 1) (set! self 1))", "self is a reserved name");
	EXPECT_ERROR(SERVER "(define-action \"a\" (param p 1) (param p 2) (set! self 1))", "duplicate variable name");
	EXPECT_ERROR(SERVER "(define-action \"a\" (param p x) (set! self 1))", "param literal must be");
	EXPECT_ERROR(SERVER "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (on-read (late))))(define-action \"late\" (set! self 1))",
		     "unknown action late");
}

TEST(ActionLimits)
{
	char	text[200000];
	u32	n = (u32)snprintf(text, sizeof(text), SERVER);
	ts_loaded_t	loaded;
	char	err[1024] = "";

	for (u32 i = 0; i < 65; i++)
		n += (u32)snprintf(text + n, sizeof(text) - n, "(define-action \"a%u\" (set! self 1))\n", i);
	EXPECT_ERROR(text, "too many define-action forms (max 64)");

	n = (u32)snprintf(text, sizeof(text), SERVER "(device \"dev-1\" (id (modbus 1))");
	for (u32 i = 0; i < 257; i++)
		n += (u32)snprintf(text + n, sizeof(text) - n, " (point \"coil-%u\" (id (modbus (coil %u))) readable writable (on-read (set! self #t)))", i, i);
	snprintf(text + n, sizeof(text) - n, ")");
	EXPECT_ERROR(text, "too many point actions on one device (max 256)");

	n = (u32)snprintf(text, sizeof(text), SERVER "(device \"dev-1\" (id (modbus 1))");
	for (u32 i = 0; i < 256; i++)
		n += (u32)snprintf(text + n, sizeof(text) - n, " (point \"coil-%u\" (id (modbus (coil %u))) readable writable (on-read (set! self #t)))", i, i);
	snprintf(text + n, sizeof(text) - n, ")");
	ASSERT_SUCCESS(ts_load_devices(text, &loaded, err, sizeof(err)));
	ASSERT_EQ(loaded.devices[0]->actions->count, 256);
}

TEST(ActionDefinitionsAreSharedByDevicesAndSeparateInstances)
{
	ts_loaded_t	c;
	char		e[1024] = "";
	u16		value = 0;

	ASSERT_SUCCESS(ts_load_devices(SERVER COUNTER_ACTION
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (counter))))(device \"dev-2\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (counter))))", &c, e, sizeof(e)));
	ASSERT_SUCCESS(read_first(c.devices[0], 1000, 3, 0, 1, &value) == 0 && value == 1);
	ASSERT_SUCCESS(read_first(c.devices[0], 1001, 3, 0, 1, &value) == 0 && value == 2);
	ASSERT_SUCCESS(read_first(c.devices[1], 1002, 3, 0, 1, &value) == 0 && value == 1);
}

TEST(ActionPublicListingShowsParams)
{
	device_t*	dev = load_device(SERVER COUNTER_ACTION
		"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (counter (step 5)))) (point \"coil-1\" (id (modbus (coil 1))) readable writable (static #f) (on-write (set! self #f))))");
	elk_action_t	a;

	ASSERT_EQ(elk_device_action_at(dev->owner, dev->name, 0, &a), ELK_OK);
	ASSERT_EQ(a.space == ELK_MODBUS_COIL && a.address == 1 && a.on_write && a.name[0] == '\0');
	ASSERT_EQ(elk_device_action_at(dev->owner, dev->name, 1, &a), ELK_OK);
	ASSERT_EQ(a.space == ELK_MODBUS_HOLDING && !a.on_write && strcmp(a.name, "counter") == 0);
	ASSERT_EQ(a.param_count == 2 && strcmp(a.params[0].name, "step") == 0 &&
		  !a.params[0].is_bool && a.params[0].number == 5);
	ASSERT_EQ(elk_device_action_at(dev->owner, dev->name, 2, &a), ELK_ERR_INVALID);
}

TEST(ActionPublicParamSetGet)
{
	device_t*	dev = load_device(SERVER
		"(define-action \"gate\" (param on #t) (param level 1.5) (set! self (if on level 0)))(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (gate))))");
	double		v = -1;
	u16		value = 0;

	ASSERT_SUCCESS(elk_device_get_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "on", &v) == ELK_OK && v == 1);
	ASSERT_SUCCESS(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "level", 7) == ELK_OK);
	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, &value) == 0 && value == 7);
	ASSERT_SUCCESS(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "on", 0) == ELK_OK);
	ASSERT_SUCCESS(elk_device_get_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "on", &v) == ELK_OK && v == 0);
	ASSERT_SUCCESS(read_first(dev, 1001, 3, 0, 1, &value) == 0 && value == 0);
	/* Rejected: a boolean takes 0 or 1, the value must be finite, and the target must exist. */
	ASSERT_EQ(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "on", 2),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "level", (double)NAN),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "nope", 1),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), true, "on", 1),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_set_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 5), false, "on", 1),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_get_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "nope", &v),
		  ELK_ERR_INVALID);
	ASSERT_EQ(elk_device_set_action_param(dev->owner, NULL, ts_find_point(dev->owner, NULL, ELK_MODBUS_HOLDING, 0), false, "on", 1),
		  ELK_ERR_INVALID);
	/* A restart keeps the current parameter values. */
	device_restart(dev, 2000);
	ASSERT_SUCCESS(elk_device_get_action_param(dev->owner, dev->name, ts_find_point(dev->owner, dev->name, ELK_MODBUS_HOLDING, 0), false, "level", &v) == ELK_OK && v == 7);
}

static struct net_http_conn_t g_conn;

/* One request through the HTTP endpoint without sockets; returns the status, the body in `*out`. */
static int
http_do(net_obs_t* obs, const char* method, const char* path, const char* body, const char** out)
{
	char	request[NET_OBS_HTTP_IN + NET_OBS_HTTP_BODY + 128];
	int	code = 0;
	char*	b;

	snprintf(request, sizeof(request), "%s %s HTTP/1.1\r\nHost: localhost\r\nContent-Length: %zu\r\n\r\n%s",
		 method, path, strlen(body), body);
	memset(&g_conn, 0, offsetof(struct net_http_conn_t, in));
	g_conn.fd = OS_SOCKET_INVALID;
	snprintf(g_conn.in, sizeof(g_conn.in), "%s", request);
	g_conn.in_len = (u32)strlen(request);
	if (!net_obs_http_feed(obs, &g_conn) || !g_conn.writing)
		return -1;
	g_conn.out[g_conn.out_len < sizeof(g_conn.out) ? g_conn.out_len : sizeof(g_conn.out) - 1] = '\0';
	sscanf(g_conn.out, "HTTP/1.1 %d", &code);
	b = strstr(g_conn.out, "\r\n\r\n");
	*out = b ? b + 4 : "";
	return code;
}

TEST(ActionHttpListAndSetParam)
{
	device_t*	dev = load_device(SERVER
		"(define-action \"gate\" (param on #t) (param level 1.5) (set! self (if on level 0)))(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0) (on-read (gate))) (point \"coil-4\" (id (modbus (coil 4))) readable writable (static #f) (on-write (set! self #f))))");
	device_t*	devs[] = { dev };
	net_obs_t	obs;
	proto_control_t	control = { 0 };
	const char*	body = "";
	u16		value = 0;

	obs_init(&obs, "tcp", devs, 1, NULL, 0);
	control.obs         = &obs;
	control.modbus      = &g_modbus;
	obs.control.handler = proto_control_handle;
	obs.control.user    = &control;
	ASSERT_EQ(http_do(&obs, "GET", "/api/devices/1/actions", "", &body), 200);
	ASSERT_EQ(body,
		  "{\"actions\":[{\"space\":\"coil\",\"address\":4,\"event\":\"write\",\"name\":\"\",\"params\":[]}," "{\"space\":\"holding\",\"address\":0,\"event\":\"read\",\"name\":\"gate\",\"params\":[" "{\"name\":\"on\",\"type\":\"bool\",\"value\":1},{\"name\":\"level\",\"type\":\"number\",\"value\":1.5}]}]," "\"next\":null}");
	ASSERT_EQ(http_do(&obs, "GET", "/api/devices/1/actions?from=1&limit=1", "", &body) == 200 &&
		  strstr(body, "\"gate\"") != NULL && strstr(body, "\"coil\"") == NULL);
	ASSERT_EQ(http_do(&obs, "GET", "/api/devices/1/actions?limit=1", "", &body) == 200 &&
		  strstr(body, "\"next\":1") != NULL);
	ASSERT_EQ(http_do(&obs, "GET", "/api/devices/1/actions?limit=0", "", &body), 400);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"name\":\"level\",\"value\":9}", &body),
		  200);
	ASSERT_SUCCESS(read_first(dev, 1000, 3, 0, 1, &value) == 0 && value == 9);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"name\":\"on\",\"value\":0}", &body), 200);
	ASSERT_EQ(http_do(&obs, "GET", "/api/devices/1/actions", "", &body) == 200 &&
		  strstr(body, "\"name\":\"on\",\"type\":\"bool\",\"value\":0") != NULL);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"name\":\"on\",\"value\":2}", &body),
		  422);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"name\":\"nope\",\"value\":1}", &body),
		  404);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/write", "{\"name\":\"on\",\"value\":1}", &body),
		  404);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/later", "{\"name\":\"on\",\"value\":1}", &body),
		  404);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/flash/0/read", "{\"name\":\"on\",\"value\":1}", &body),
		  404);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"value\":1}", &body),
		  400);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"name\":1,\"value\":1}", &body),
		  400);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0/read", "{\"name\":\"on\",\"values\":[1]}", &body),
		  400);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/holding/0/value", "{\"name\":\"on\",\"value\":1}", &body),
		  400);
	ASSERT_EQ(http_do(&obs, "POST", "/api/devices/1/actions", "", &body), 405);
	ASSERT_EQ(http_do(&obs, "GET", "/api/devices/1/actions/holding/0/read", "", &body), 405);
	ASSERT_EQ(http_do(&obs, "PUT", "/api/devices/1/actions/holding/0", "{}", &body), 404);
	ASSERT_EQ(obs.metrics.control_requests[0] + obs.metrics.control_requests[1] > 10);
}

TEST(ActionHttpListPagesWithinTheResponseLimit)
{
	static char	text[200000];
	static char	pname[65];
	device_t*	dev = NULL;
	device_t*	devs[1];
	net_obs_t	obs;
	proto_control_t	control = { 0 };
	const char*	body = "";
	u32		used = 0;
	u32		seen = 0;
	u32		from = 0;
	u32		pages = 0;

	used += (u32)snprintf(text + used, sizeof(text) - used, "%s(define-action \"big\"", SERVER);
	for (u32 p = 0; p < 16; p++)
	{
		memset(pname, 'a' + (int)p, 63);
		pname[63] = '\0';
		used += (u32)snprintf(text + used, sizeof(text) - used, " (param %s %u)", pname, p);
	}
	used += (u32)snprintf(text + used, sizeof(text) - used, " (set! self 1))(device \"dev-1\" (id (modbus 1))");
	for (u32 a = 0; a < 200; a++)
		used += (u32)snprintf(text + used, sizeof(text) - used, " (point \"holding-%u\" (id (modbus (holding %u))) readable writable (static 0) (on-read (big)))", a, a);
	snprintf(text + used, sizeof(text) - used, ")");
	dev = load_device(text);
	devs[0] = dev;
	obs_init(&obs, "tcp", devs, 1, NULL, 0);
	control.obs         = &obs;
	control.modbus      = &g_modbus;
	obs.control.handler = proto_control_handle;
	obs.control.user    = &control;
	for (;;)
	{
		char		path[96];
		const char*	p;

		snprintf(path, sizeof(path), "/api/devices/1/actions?from=%u&limit=256", from);
		ASSERT_EQ(http_do(&obs, "GET", path, "", &body), 200);
		for (p = body; (p = strstr(p, "\"event\":")) != NULL; p++)
			seen++;
		pages++;
		p = strstr(body, "\"next\":");
		ASSERT_EQ(p != NULL);
		if (strncmp(p, "\"next\":null", 11) == 0)
			break;
		from = (u32)strtoul(p + 7, NULL, 10);
		ASSERT_EQ(pages < 100);
	}
	ASSERT_EQ(seen == 200 && pages > 1);
}
