/* Remotes: (remote ...) config, the remote-* statements and expressions in actions and machines,
 * and the runtime that talks to a real PLC (here a second library endpoint on its own thread)
 * without ever blocking the slave side. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "config/config.h"
#include "api/remote.h"
#include "elk.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_config.h"
#include <pthread.h>
#include <sys/socket.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

typedef struct svc_t svc_t;

/** @brief A context with one endpoint stepped on its own thread. */
struct svc_t
{
	elk_t*		ctx;
	const char*	endpoint;
	u16			port;
	pthread_t		thread;
	bool			running;
	atomic_bool		stop;
};

static void*
svc_thread(void* arg)
{
	svc_t* s = arg;

	while (!atomic_load(&s->stop))
		(void)elk_step(s->ctx, 200);	/* long: only a remote reply can end it early */
	return NULL;
}

static bool
add_point(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double value)
{
	elk_point_t p = { .name = ts_point_name(space, address), .ids[0] = ELK_MODBUS_POINT(space, address),
			     .type = space == ELK_MODBUS_COIL || space == ELK_MODBUS_DISCRETE ? ELK_TYPE_BOOL : ELK_TYPE_U16,
			     .readable = true };

	if (p.type == ELK_TYPE_BOOL)
		p.value.as_bool = value != 0;
	else
		p.value.as_u16 = (uint16_t)value;
	return elk_device_add_point(ctx, device, &p) == ELK_OK;
}

/* The PLC: holding 3 = 77, holding 5 = 0, input 3 = 1234, coil 4 = off, discrete 2 = on. */
static bool
plc_start(svc_t* s, bool serve)
{
	elk_endpoint_options_t	o = { 0 };

	memset(s, 0, sizeof(*s));
	s->port = ts_free_port();
	elk_create(&s->ctx);
	if (!s->ctx || !s->port)
		return false;
	elk_add_device(s->ctx, &(elk_device_options_t){ .name = "plc", .ids = { ELK_MODBUS_UNIT(1) } });
	if (!add_point(s->ctx, "plc", ELK_MODBUS_HOLDING, 3, 77) ||
	    !add_point(s->ctx, "plc", ELK_MODBUS_HOLDING, 5, 0) ||
	    !add_point(s->ctx, "plc", ELK_MODBUS_INPUT, 3, 1234) ||
	    !add_point(s->ctx, "plc", ELK_MODBUS_COIL, 4, 0) ||
	    !add_point(s->ctx, "plc", ELK_MODBUS_DISCRETE, 2, 1))
		return false;
	if (elk_device_add_endpoint(s->ctx, "plc", "ep") != ELK_OK)
		return false;
	o.id = "ep";
	o.port = s->port;
	ts_endpoint_create(s->ctx, &o, &s->endpoint);
	if (!s->endpoint)
		return false;
	if (serve)
		s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return !serve || s->running;
}

/* Loads `text` as a config of a new context and serves its first endpoint. */
static bool
main_start(svc_t* s, const char* text, char* error, size_t error_cap)
{
	char	path[64];
	FILE*	f;

	memset(s, 0, sizeof(*s));
	elk_create(&s->ctx);
	if (!s->ctx ||
	    !ts_temp_file(path, sizeof(path), "/tmp/elk-remote-XXXXXX") ||
	    !(f = fopen(path, "wb")))
		return false;
	fputs(text, f);
	fclose(f);
	if (elk_load_config(s->ctx, ELK_CONFIG_FILE, path) != ELK_OK)
	{
		snprintf(error, error_cap, "%s", elk_last_error(s->ctx));
		unlink(path);
		return false;
	}
	unlink(path);
	ts_endpoint_create_from_config(s->ctx, &s->endpoint);
	if (!s->endpoint)
		return false;
	s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return s->running;
}

/* Safe to call twice and on a service that never started. */
static void
svc_stop(void* arg)
{
	svc_t* s = arg;

	if (s->running)
	{
		atomic_store(&s->stop, true);
		pthread_join(s->thread, NULL);
	}
	if (s->endpoint)
		elk_remove_endpoint(s->ctx, s->endpoint);
	if (s->ctx)
		elk_destroy(s->ctx);
	memset(s, 0, sizeof(*s));
}

static elk_client_t*
open_client(u16 port)
{
	elk_client_options_t	o = { 0 };
	elk_client_t*	c = NULL;

	o.port       = port;
	o.timeout_ms = 2000;
	elk_client_open(&o, &c);
	return c;
}

static bool
holding_is(elk_client_t* c, uint16_t address, uint16_t want, u32 within_ms)
{
	for (u64 end = os_now_ms() + within_ms;; usleep(5000))
	{
		uint16_t v = 0xFFFF;

		if (ts_read_holding_registers(c, 1, address, 1, &v) == ELK_OK && v == want)
			return true;
		if (os_now_ms() > end)
			return false;
	}
}

static bool
coil_is(elk_client_t* c, uint16_t address, bool want, u32 within_ms)
{
	for (u64 end = os_now_ms() + within_ms;; usleep(5000))
	{
		uint8_t v = 2;

		if (ts_read_coils(c, 1, address, 1, &v) == ELK_OK && v == want)
			return true;
		if (os_now_ms() > end)
			return false;
	}
}

/* ---- config ---- */

#define EXPECT_ERROR(text, fragment)							\
	do {										\
		static config_t	c;							\
		char		e[1024] = "";						\
		memset(&c, 0, sizeof(c));						\
		ASSERT_FAILURE(ts_load_config_text((text), &c, e, sizeof(e)));			\
		ASSERT_MSG(strstr(e, (fragment)) != NULL, "wanted '%s' in: %s",	\
			   (fragment), e);						\
	} while (0)

#define REMOTE	"(remote \"plc\" (port 4242))\n"
#define X16	"xxxxxxxxxxxxxxxx"
#define X128	X16 X16 X16 X16 X16 X16 X16 X16
#define DEVICE(body)	"(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f))" body ")"

TEST(RemoteHubTruncateForgetsTheLaterRemotes)
{
	remote_hub_t*	hub   = NULL;
	arena_t*	arena = ARENA_ALLOC();

	ASSERT_MSG(arena != NULL, "arena");
	hub = ARENA_PUSH_STRUCT(arena, remote_hub_t);
	remote_hub_init(hub);
	ASSERT_EQ(remote_hub_add(hub, arena, "a", NULL, 1, "x") == NULL, true);
	ASSERT_EQ(remote_hub_add(hub, arena, "b", NULL, 2, "y") == NULL, true);
	ASSERT_EQ(remote_hub_add(hub, arena, "c", NULL, 3, "z") == NULL, true);
	remote_hub_truncate(hub, 1);
	ASSERT_EQ(hub->count, 1u);
	ASSERT_EQ(remote_hub_find(hub, "a"), 0u);
	ASSERT_EQ(remote_hub_find(hub, "b") == REMOTE_MAX, true);
	/* The names are free again. */
	ASSERT_EQ(remote_hub_add(hub, arena, "b", NULL, 2, "y") == NULL, true);
	remote_hub_truncate(hub, 5);
	ASSERT_EQ(hub->count, 2u);
	remote_hub_truncate(hub, 0);
	ASSERT_EQ(hub->count, 0u);
	arena_release(arena);
}

TEST(RemoteHubRemoveKeepsTheOtherIndices)
{
	remote_hub_t*	hub   = NULL;
	arena_t*	arena = ARENA_ALLOC();

	ASSERT_MSG(arena != NULL, "arena");
	hub = ARENA_PUSH_STRUCT(arena, remote_hub_t);
	remote_hub_init(hub);
	ASSERT_EQ(remote_hub_add(hub, arena, "a", NULL, 1, "x") == NULL, true);
	ASSERT_EQ(remote_hub_add(hub, arena, "b", NULL, 2, "y") == NULL, true);
	ASSERT_EQ(remote_hub_add(hub, arena, "c", NULL, 3, "z") == NULL, true);
	remote_hub_remove(hub, 1);
	ASSERT_EQ(hub->count, 3u);			/* the place stays: "c" is still number 2 */
	ASSERT_EQ(remote_hub_find(hub, "c"), 2u);
	ASSERT_EQ(remote_hub_find(hub, "b") == REMOTE_MAX, true);
	ASSERT_EQ(remote_hub_live(hub), 2u);
	ASSERT_EQ(remote_hub_nth(hub, 1) == hub->remotes[2], true);
	ASSERT_EQ(remote_hub_nth(hub, 2) == NULL, true);
	ASSERT_EQ(hub->ops.ok(hub, 1), false);		/* a request to the gone place fails like a down remote */
	ASSERT_EQ(hub->ops.write(hub, 1, &(remote_target_t){ .space = SPACE_COIL, .type = VT_BOOL }, &(val_t){ .type = VAL_BOOL, .b = true }), false);
	remote_hub_remove(hub, 2);			/* the last one: the free place before it goes too */
	ASSERT_EQ(hub->count, 1u);
	remote_hub_truncate(hub, 0);
	ASSERT_EQ(hub->count, 0u);
	arena_release(arena);
}

TEST(RemoteHubReusesTheMemoryOfARemovedRemote)
{
	remote_hub_t*	hub   = NULL;
	arena_t*	arena = ARENA_ALLOC();
	remote_t*	first;

	ASSERT_MSG(arena != NULL, "arena");
	hub = ARENA_PUSH_STRUCT(arena, remote_hub_t);
	remote_hub_init(hub);
	ASSERT_EQ(remote_hub_add(hub, arena, "a", NULL, 1, "x") == NULL, true);
	first = hub->remotes[0];
	first->sent = 9;
	remote_hub_remove(hub, 0);
	ASSERT_EQ(hub->spare_count, 1u);
	ASSERT_EQ(remote_hub_add(hub, arena, "b", NULL, 2, "y") == NULL, true);
	ASSERT_EQ(hub->remotes[0] == first, true);
	ASSERT_EQ(hub->spare_count, 0u);
	ASSERT_EQ(hub->remotes[0]->sent, 0u);		/* as new: nothing of "a" is left */
	ASSERT_EQ(hub->remotes[0]->removed, false);
	remote_hub_truncate(hub, 0);
	arena_release(arena);
}

TEST(RemoteConfigIsRead)
{
	static config_t	c;
	char		e[1024] = "";

	memset(&c, 0, sizeof(c));
	/* Declared after the device that uses it: remotes are read first. */
	ASSERT_EQ(ts_load_config_text(DEVICE("(point \"coil-1\" (id (modbus (coil 1))) readable writable (static #f) (on-write (remote-write \"b\" (holding 1) 2)))")
			    "(remote \"a\" (transport udp) (address \"10.0.0.7\") (port 502) (unit-id 9) (timeout-ms 250) (retries 2)"
			    " (byte-timeout-ms 40))\n"
			    "(remote \"b\" (transport rtu-device) (path \"/dev/ttyUSB0\") (baud 19200) (parity even) (stop-bits 2))\n",
			    &c, e, sizeof(e)));
	ASSERT_EQ(c.remote_count == 2 && c.remote_base == 0);
	ASSERT_EQ(strcmp(c.remotes[0].name, "a") == 0 && c.remotes[0].options.transport == ELK_TRANSPORT_UDP);
	ASSERT_EQ(strcmp(c.remotes[0].options.address, "10.0.0.7") == 0 && c.remotes[0].options.port == 502 && c.remotes[0].unit_id == 9);
	ASSERT_EQ(c.remotes[0].options.timeout_ms == 250 && c.remotes[0].options.retries == 2 && c.remotes[0].options.byte_timeout_ms == 40);
	ASSERT_EQ(c.remotes[1].options.transport == ELK_TRANSPORT_RTU_DEVICE && strcmp(c.remotes[1].options.path, "/dev/ttyUSB0") == 0);
	ASSERT_EQ(c.remotes[1].options.baud == 19200 && c.remotes[1].options.parity == ELK_PARITY_EVEN && c.remotes[1].options.stop_bits == 2);
	ASSERT_EQ(c.remotes[1].unit_id == 1 && c.remotes[1].options.timeout_ms == 1000 && c.remotes[1].options.retries == 0);
}

TEST(RemoteConfigRs485)
{
	{
		static config_t	cfg;
		char		err[1024] = "";

		memset(&cfg, 0, sizeof(cfg));
		ASSERT_EQ(ts_load_config_text(DEVICE("")
				    "(remote \"a\" (transport rtu-device) (path \"/dev/ttyUSB0\") (rs485 kernel) (rts-active low)"
				    " (rts-delay-before-us 2000) (rts-delay-after-us 3000))\n"
				    "(remote \"b\" (transport ascii-device) (path \"/dev/ttyUSB1\"))\n"
				    "(remote \"c\" (transport rtu-device) (path \"/dev/ttyUSB2\") (rs485 rts) (rts-delay-after-us 750))\n",
				    &cfg, err, sizeof(err)));
		ASSERT_EQ(cfg.remotes[0].options.rs485.mode, ELK_RS485_KERNEL);
		ASSERT_EQ(cfg.remotes[0].options.rs485.rts_active_low, true);
		ASSERT_EQ(cfg.remotes[0].options.rs485.rts_delay_before_us, 2000);
		ASSERT_EQ(cfg.remotes[0].options.rs485.rts_delay_after_us, 3000);
		ASSERT_EQ(cfg.remotes[1].options.rs485.mode, ELK_RS485_OFF);
		ASSERT_EQ(cfg.remotes[1].options.rs485.rts_active_low, false);
		ASSERT_EQ(cfg.remotes[2].options.rs485.mode, ELK_RS485_RTS);
		ASSERT_EQ(cfg.remotes[2].options.rs485.rts_delay_after_us, 750);
	}

	EXPECT_ERROR("(remote \"plc\" (transport rtu-device) (path \"/dev/" X128 "\"))\n" DEVICE(""),
		     "remote: path is too long (max 127 characters)");
	EXPECT_ERROR("(remote \"plc\" (port 1) (rs485 kernel))\n" DEVICE(""), "rs485 is not valid for transport tcp");
	EXPECT_ERROR("(remote \"plc\" (transport udp) (port 1) (rts-active low))\n" DEVICE(""), "rts-active is not valid for transport udp");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-device) (path \"/dev/x\") (rs485 auto))\n" DEVICE(""), "expected one of: off, kernel, rts");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-device) (path \"/dev/x\") (rts-delay-after-us 100001))\n" DEVICE(""), "rts-delay-after-us");
}

TEST(RemoteConfigErrors)
{
	EXPECT_ERROR("(remote)\n" DEVICE(""), "expected (remote \"NAME\"");
	EXPECT_ERROR("(remote plc (port 1))\n" DEVICE(""), "expected (remote \"NAME\"");
	EXPECT_ERROR("(remote \"a b\" (port 1))\n" DEVICE(""), "name 'a b' must be");
	EXPECT_ERROR(REMOTE REMOTE DEVICE(""), "declared more than once");
	EXPECT_ERROR("(remote \"plc\")\n" DEVICE(""), "a port is required");
	EXPECT_ERROR("(remote \"plc\" (port 1) (transport ftp))\n" DEVICE(""), "expected one of");
	EXPECT_ERROR("(remote \"plc\" (port 1) (bogus 1))\n" DEVICE(""), "bogus");
	EXPECT_ERROR("(remote \"plc\" (port 1) (address \"plc.example\"))\n" DEVICE(""), "must be an IP address");
	EXPECT_ERROR("(remote \"plc\" (port 1) (path \"/dev/x\"))\n" DEVICE(""), "path is not valid for transport tcp");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-device))\n" DEVICE(""), "needs (path");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-device) (path \"/dev/x\") (port 1))\n" DEVICE(""), "port is not valid for transport rtu-device");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-device) (path \"/dev/x\") (data-bits 7))\n" DEVICE(""), "8 data bits");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-device) (path \"/dev/x\") (baud 1234))\n" DEVICE(""), "standard termios rate");
	EXPECT_ERROR("(remote \"plc\" (transport udp) (port 1) (tls (ca-certificate \"x\")))\n" DEVICE(""), "tls");
	EXPECT_ERROR("(remote \"plc\" (port 1) (unit-id 0))\n" DEVICE(""), "unit-id");
	EXPECT_ERROR("(remote \"plc\" (transport rtu-tcp) (port 1) (unit-id 248))\n" DEVICE(""), "unit-id");
	EXPECT_ERROR("(remote \"plc\" (port 1) (retries 11))\n" DEVICE(""), "retries");
	EXPECT_ERROR("(remote \"plc\" (port 1) (timeout-ms 0))\n" DEVICE(""), "timeout-ms");
	EXPECT_ERROR(REMOTE "(remote \"a\" (port 1))(remote \"b\" (port 1))(remote \"c\" (port 1))(remote \"d\" (port 1))"
		     "(remote \"e\" (port 1))(remote \"f\" (port 1))(remote \"g\" (port 1))(remote \"h\" (port 1))\n"
		     DEVICE(""), "too many (remote ...) forms");
}

TEST(RemoteStatementErrors)
{
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write \"nope\" (holding 1) 1)))"),
		     "unknown remote 'nope'");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write plc (holding 1) 1)))"),
		     "named by a string");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write \"plc\" (input 1) 1)))"),
		     "only be written at a coil or a holding register");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write \"plc\" (coil 1) 1)))"),
		     "must be a boolean");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write \"plc\" (holding 1) #t)))"),
		     "must be a number");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write \"plc\" (holding 1))))"),
		     "expected (remote-write");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-write \"plc\" (holding 1) 1 (unit 0))))"),
		     "(unit N)");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-read \"plc\" (input 1) (holding 1))))"),
		     "expected (into TARGET)");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-read \"plc\" (coil 1) (into (holding 1)))))"),
		     "reads a boolean");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-read \"plc\" (input 1) (into (holding 9)))))"),
		     "into target must name the first address of a configured point");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (remote-read \"plc\" (input 1) (into nope))))"),
		     "unknown variable name");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (set! self (remote-ok? \"plc\"))))"),
		     "assignment value has the wrong type");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (set! self (remote-age-ms \"x\"))))"),
		     "unknown remote 'x'");
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0) (on-write (set! self (remote-ok?))))"),
		     "expected (remote-ok? \"REMOTE\")");
	/* A machine owns the into target: it cannot also be the target of an action. */
	EXPECT_ERROR(REMOTE DEVICE("(point \"holding-2\" (id (modbus (holding 2))) readable writable (static 0)) (point \"holding-3\" (id (modbus (holding 3))) readable writable (static 0) (on-read (remote-read \"plc\" (input 1) (into (holding 2)))))"
				   "(machine m (initial a) (state a (on-tick (set! (holding 2) 1))))"),
		     "driven by a machine");
}

TEST(RemoteStatementsCompileInActionsDefinedActionsAndMachines)
{
	static config_t	c;
	char		e[1024] = "";

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text(REMOTE
			    "(define-action \"ping\" (remote-write \"plc\" (coil 2) #t (unit 3)))\n"
			    DEVICE("(point \"coil-1\" (id (modbus (coil 1))) readable writable (static #f) (on-write (ping)))"
				   "(point \"holding-2\" (id (modbus (holding 2))) readable writable (static 0) (on-read (var n 0)"
				   "   (remote-read \"plc\" (input 4) (into n))"
				   "   (set! self (if (remote-ok? \"plc\") n (remote-age-ms \"plc\")))))"
				   "(point \"holding-3\" (id (modbus (holding 3))) readable writable (static 0))(point \"holding-4\" (id (modbus (holding 4))) readable writable (static 0))"
				   "(machine poll (initial run) (var v 0)"
				   "  (state run (on-tick (remote-read \"plc\" (holding 8) (into (holding 3)))"
				   "                      (remote-read \"plc\" (input 8) (into v))"
				   "                      (remote-write \"plc\" (holding 9) v)"
				   "                      (set! (holding 4) (remote-age-ms \"plc\")))))"),
			    &c, e, sizeof(e)));
}

/* ---- runtime ---- */

static void
config_text(char* out, size_t cap, u16 plc_port, u16 main_port, const char* options)
{
	snprintf(out, cap,
		 "(remote \"plc\" (address \"127.0.0.1\") (port %u) (unit-id 1) %s)\n(endpoint \"ep\" (transport tcp) (port %u))\n(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f) (on-write (when self\n      (remote-write \"plc\" (holding 5) 1)\n      (remote-write \"plc\" (coil 4) #t)\n      (remote-read \"plc\" (input 3) (into (holding 7)))\n      (remote-read \"plc\" (discrete 2) (into (coil 6)))))) (point \"coil-6\" (id (modbus (coil 6))) readable writable (static #f)) (point \"holding-7\" (id (modbus (holding 7))) readable writable (static 0)) (point \"coil-2\" (id (modbus (coil 2))) readable writable (static #f) (on-read (set! self (remote-ok? \"plc\")))) (point \"holding-9\" (id (modbus (holding 9))) readable writable (static 0) (on-read (set! self (min 60000 (remote-age-ms \"plc\"))))))\n",
		 plc_port, options, main_port);
}

TEST(RemoteWriteAndReadReachThePlc)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	elk_client_t*	slave;
	elk_client_t*	direct;
	elk_remote_info_t	info;
	u64			start;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(plc.port != 0);
	/* The main side needs its own port, found before the config is written. */
	{
		u16 main_port = ts_free_port();

		config_text(text, sizeof(text), plc.port, main_port, "(timeout-ms 500)");
		ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
		primary.port = main_port;
	}
	slave  = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	direct = open_client(plc.port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(slave != NULL && direct != NULL);

	/* Before the first request the remote is unknown: not ok, age "never". */
	ASSERT_EQ(coil_is(slave, 2, false, 0));
	ASSERT_EQ(holding_is(slave, 9, 60000, 0));
	ASSERT_EQ(ts_remote_count(primary.ctx), 1);

	start = os_now_ms();
	ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
	ASSERT_EQ(os_now_ms() - start < 150);		/* the slave answered without waiting for the PLC */
	ASSERT_EQ(holding_is(direct, 5, 1, 2000));	/* remote-write */
	ASSERT_EQ(coil_is(direct, 4, true, 2000));
	ASSERT_EQ(holding_is(slave, 7, 1234, 2000));	/* remote-read into a point */
	ASSERT_EQ(coil_is(slave, 6, true, 2000));
	ASSERT_EQ(coil_is(slave, 2, true, 2000));	/* remote-ok? */
	ASSERT_EQ(holding_is(slave, 9, 0, 0) || coil_is(slave, 2, true, 0));

	ASSERT_EQ(elk_remote_info(primary.ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.ok && info.has_replied && info.sent == 4 && info.replied == 4 && info.failed == 0);
	ASSERT_EQ(info.dropped == 0 && info.queued == 0 && info.last_error[0] == '\0');
	ASSERT_EQ(strcmp(info.name, "plc") == 0 && info.unit_id == 1);
	ASSERT_EQ((void*)strstr(info.endpoint, "tcp 127.0.0.1:"), info.endpoint);

}

/* What the on-write action of config_text() does for coil 0, from a point callback of a
 * code-built device. */
static uint8_t
forward_coil(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	(void)point;
	(void)user;

	if (access->payload.table.space != ELK_MODBUS_COIL ||
	    access->payload.table.address != 0 ||
	    !access->payload.table.values[0])
		return 0;
	(void)ts_remote_write16(ctx, "plc", 0, ELK_MODBUS_HOLDING, 5, 1);
	(void)ts_remote_write16(ctx, "plc", 0, ELK_MODBUS_COIL, 4, 1);
	(void)ts_remote_read16(ctx, "plc", 0, ELK_MODBUS_INPUT, 3, device, ELK_MODBUS_HOLDING, 7);
	(void)ts_remote_read16(ctx, "plc", 0, ELK_MODBUS_DISCRETE, 2, device, ELK_MODBUS_COIL, 6);
	return 0;
}

TEST(RemoteHostRequestsFromACallbackReachThePlc)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	elk_client_options_t	ro = { 0 };
	elk_endpoint_options_t	so = { 0 };
	elk_client_t*	slave;
	elk_client_t*	direct;
	elk_remote_info_t	info;
	u64			start;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(elk_create(&primary.ctx), ELK_OK);
	ro.port       = plc.port;
	ro.timeout_ms = 500;
	ASSERT_EQ(elk_context_add_remote(primary.ctx, "plc", &ro, 1), ELK_OK);
	ASSERT_EQ(elk_add_device(primary.ctx, &(elk_device_options_t){ .name = "main", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(add_point(primary.ctx, "main", ELK_MODBUS_COIL, 0, 0) && add_point(primary.ctx, "main", ELK_MODBUS_COIL, 6, 0) &&
		  add_point(primary.ctx, "main", ELK_MODBUS_HOLDING, 7, 0));
	ASSERT_EQ(elk_device_add_endpoint(primary.ctx, "main", "ep"), ELK_OK);
	ASSERT_EQ(ts_set_hook(primary.ctx, "main", ts_find_point(primary.ctx, "main", ELK_MODBUS_COIL, 0), ELK_HOOK_AFTER_WRITE, forward_coil, primary.ctx), ELK_OK);
	primary.port = ts_free_port();
	so.id        = "ep";
	so.port      = primary.port;
	ASSERT_EQ(primary.port != 0 && ts_endpoint_create(primary.ctx, &so, &primary.endpoint) == ELK_OK);
	primary.running = pthread_create(&primary.thread, NULL, svc_thread, &primary) == 0;
	ASSERT_EQ(primary.running);
	slave  = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	direct = open_client(plc.port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(slave != NULL && direct != NULL);

	start = os_now_ms();
	ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
	ASSERT_EQ(os_now_ms() - start < 150);		/* the callback queued, it did not wait for the PLC */
	ASSERT_EQ(holding_is(direct, 5, 1, 2000));
	ASSERT_EQ(coil_is(direct, 4, true, 2000));
	ASSERT_EQ(holding_is(slave, 7, 1234, 2000));
	ASSERT_EQ(coil_is(slave, 6, true, 2000));
	ASSERT_EQ(elk_remote_info(primary.ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(info.ok && info.sent == 4 && info.replied == 4 && info.failed == 0);
}

TEST(RemoteUnreachableNeverBlocksTheSlave)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	elk_client_t*	slave;
	elk_remote_info_t	info;
	u16			main_port = ts_free_port();
	u64			worst = 0;

	/* A PLC that accepts connections (the kernel does) and never answers. */
	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, false));
	config_text(text, sizeof(text), plc.port, main_port, "(timeout-ms 3000)");
	DEFER(svc_stop, &primary);
	ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
	primary.port = main_port;
	slave = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	ASSERT_EQ(slave != NULL);

	for (u32 i = 0; i < 12; i++)
	{
		u64		t = os_now_ms();
		uint8_t		coil = 9;
		uint16_t	age = 0;

		ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
		ASSERT_EQ(ts_read_coils(slave, 1, 2, 1, &coil) == ELK_OK && coil == 0);
		ASSERT_EQ(ts_read_holding_registers(slave, 1, 9, 1, &age), ELK_OK);
		if (os_now_ms() - t > worst)
			worst = os_now_ms() - t;
	}
	ASSERT_EQ(worst < 200);	/* three slave requests per round; the PLC's 3 s timeout never shows */

	ASSERT_EQ(elk_remote_info(primary.ctx, "plc", &info), ELK_OK);
	ASSERT_EQ(!info.ok && !info.has_replied);
	ASSERT_EQ(info.sent, 1);			/* one in flight, the rest waits */
	ASSERT_EQ(info.queued == 16 && info.dropped == 12 * 4 - 1 - 16);
}

TEST(RemoteDeadPortFailsFastAndRecovers)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	elk_client_t*	slave;
	elk_client_t*	direct;
	elk_remote_info_t	info;
	u16			main_port = ts_free_port();
	u16			plc_port = ts_free_port();
	u64			end;

	/* Nothing listens on the PLC port: connections are refused, requests fail, the slave is fine. */
	config_text(text, sizeof(text), plc_port, main_port, "(timeout-ms 200)");
	DEFER(svc_stop, &primary);
	ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
	primary.port = main_port;
	slave = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	ASSERT_EQ(slave != NULL);
	ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
	for (end = os_now_ms() + 2000; os_now_ms() < end;)
	{
		if (elk_remote_info(primary.ctx, "plc", &info) == ELK_OK && info.failed >= 4)
			break;
		usleep(5000);
	}
	ASSERT_EQ(info.failed == 4 && !info.ok && strstr(info.last_error, "connect") != NULL);
	ASSERT_EQ(coil_is(slave, 2, false, 0));

	/* The PLC comes up on that port: the next requests reconnect by themselves. */
	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, false));
	svc_stop(&plc);
	{
		elk_endpoint_options_t	o = { 0 };

		elk_create(&plc.ctx);
		elk_add_device(plc.ctx, &(elk_device_options_t){ .name = "plc", .ids = { ELK_MODBUS_UNIT(1) } });
		ASSERT_EQ(add_point(plc.ctx, "plc", ELK_MODBUS_HOLDING, 5, 0) && add_point(plc.ctx, "plc", ELK_MODBUS_COIL, 4, 0) &&
			  add_point(plc.ctx, "plc", ELK_MODBUS_INPUT, 3, 1234) && add_point(plc.ctx, "plc", ELK_MODBUS_DISCRETE, 2, 1));
		ASSERT_EQ(elk_device_add_endpoint(plc.ctx, "plc", "ep"), ELK_OK);
		o.id = "ep";
		o.port = plc_port;
		ts_endpoint_create(plc.ctx, &o, &plc.endpoint);
		ASSERT_EQ(plc.endpoint != NULL);
		plc.running = pthread_create(&plc.thread, NULL, svc_thread, &plc) == 0;
		ASSERT_EQ(plc.running);
	}
	direct = open_client(plc_port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(direct != NULL);
	ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
	ASSERT_EQ(holding_is(direct, 5, 1, 2000));
	ASSERT_EQ(coil_is(slave, 2, true, 2000));
}

TEST(RemoteMachineReadsIntoAVariableAndAPoint)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	elk_client_t*	slave;
	u16			main_port = ts_free_port();

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	snprintf(text, sizeof(text),
		 "(remote \"plc\" (port %u))\n(endpoint \"ep\" (transport tcp) (port %u))\n(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)) (point \"holding-1\" (id (modbus (holding 1))) readable writable (static 0)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f)) (machine poll (initial run) (var seen 0)\n    (state run (on-tick (remote-read \"plc\" (input 3) (into seen))\n                        (remote-read \"plc\" (holding 3) (into (holding 1)))\n                        (set! (holding 0) seen)\n                        (set! (coil 0) (remote-ok? \"plc\"))))))\n",
		 plc.port, main_port);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
	primary.port = main_port;
	slave = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	ASSERT_EQ(slave != NULL);
	ASSERT_EQ(holding_is(slave, 0, 1234, 2000));	/* machine variable, filled by a reply */
	ASSERT_EQ(holding_is(slave, 1, 77, 2000));	/* machine point, filled by a reply */
	ASSERT_EQ(coil_is(slave, 0, true, 2000));
}

TEST(RemoteDeclaredWithTheApiIsUsableFromAConfig)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	elk_client_options_t	o = { 0 };
	elk_client_t*	slave;
	elk_client_t*	direct;
	elk_endpoint_options_t	so = { 0 };
	char			path[64];
	FILE*			f;
	char			text[512];

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	DEFER(svc_stop, &primary);
	elk_create(&primary.ctx);
	o.port = plc.port;
	ASSERT_EQ(elk_context_add_remote(primary.ctx, "plc", &o, 1), ELK_OK);
	snprintf(text, sizeof(text),
		 "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f) (on-write (remote-write \"plc\" (holding 5) 9))))\n");
	ASSERT_EQ(ts_temp_file(path, sizeof(path), "/tmp/elk-remote-XXXXXX"));
	DEFER(ts_defer_unlink, path);
	f = fopen(path, "wb");
	ASSERT_EQ(f != NULL);
	fputs(text, f);
	fclose(f);
	ASSERT_EQ(elk_load_config(primary.ctx, ELK_CONFIG_FILE, path), ELK_OK);
	/* The config has no (endpoint ...): the C-API endpoint below needs the device bound to it. */
	ASSERT_EQ(elk_device_add_endpoint(primary.ctx, ts_device_at(primary.ctx, 0), "ep"), ELK_OK);
	/* A file may not declare the name again. */
	f = fopen(path, "wb");
	fputs("(remote \"plc\" (port 1))\n(device \"dev-2\" (id (modbus 2)))\n", f);
	fclose(f);
	ASSERT_EQ(elk_load_config(primary.ctx, ELK_CONFIG_FILE, path), ELK_ERR_CONFIG);
	ASSERT_EQ(strstr(elk_last_error(primary.ctx), "declared more than once") != NULL);

	primary.port = ts_free_port();
	so.id        = "ep";
	so.port      = primary.port;
	ts_endpoint_create(primary.ctx, &so, &primary.endpoint);
	ASSERT_EQ(primary.endpoint != NULL);
	primary.running = pthread_create(&primary.thread, NULL, svc_thread, &primary) == 0;
	ASSERT_EQ(primary.running);
	slave  = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	direct = open_client(plc.port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(slave != NULL && direct != NULL);
	ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
	ASSERT_EQ(holding_is(direct, 5, 9, 2000));
}

TEST(GatewayConfigIsRead)
{
	ts_loaded_t	c;
	char		e[1024] = "";

	/* The remote may be declared after the device; the second form sets the upstream unit. */
	ASSERT_EQ(ts_load_devices("(device \"a\" (id (modbus 1)) (gateway \"b\" (unit-id 7)))\n(device \"dev-2\" (id (modbus 2)) (gateway \"a\") (note \"x\") (fault (kind delay) (delay-ms 5)))\n(remote \"a\" (port 1))(remote \"b\" (port 2))\n", &c, e, sizeof(e)));
	ASSERT_EQ(c.device_count, 2);
	ASSERT_EQ(c.devices[0]->gateway && c.devices[0]->gateway_remote == 1 && c.devices[0]->gateway_unit == 7);
	ASSERT_EQ(c.devices[1]->gateway && c.devices[1]->gateway_remote == 0 && c.devices[1]->gateway_unit == 0);
	ASSERT_EQ(c.devices[0]->point_count, 0);
}

TEST(GatewayConfigErrors)
{
	EXPECT_ERROR("(device \"dev-1\" (id (modbus 1)) (gateway \"nope\"))", "unknown remote 'nope'");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway plc))", "expected (gateway");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway))", "expected (gateway");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\" (unit-id 256)))", "unit-id");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\" (unit-id -1)))", "unit-id");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\" (port 1)))", "unknown option 'port'");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\") (gateway \"plc\"))", "gateway is given more than once");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\") (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0)))", "cannot also have");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f)) (gateway \"plc\"))", "cannot also have");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\") (function \"fc\" (id (modbus #x41)) (on (modbus \"\") (echo))))", "cannot also have");
	EXPECT_ERROR(REMOTE "(device \"dev-1\" (id (modbus 1)) (gateway \"plc\") (machine m (initial a) (state a)))", "cannot also have");
}

TEST(GatewayDeviceFromAConfigForwardsToTheRemote)
{
	svc_t			plc = { 0 };
	svc_t			gw = { 0 };
	elk_client_t*	c;
	elk_device_info_t	info;
	u16			port;
	char			text[512];
	char			error[256] = "";
	uint16_t		v = 0;

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	DEFER(svc_stop, &gw);
	port = ts_free_port();
	snprintf(text, sizeof(text),
		 "(remote \"plc\" (address \"127.0.0.1\") (port %u) (timeout-ms 1000))\n(endpoint \"ep\" (transport tcp) (port %u))\n(device \"front\" (id (modbus 5)) (gateway \"plc\" (unit-id 1)))\n",
		 plc.port, port);
	ASSERT_MSG(main_start(&gw, text, error, sizeof(error)), "%s", error);
	ASSERT_EQ(elk_device_info(gw.ctx, ts_device_at(gw.ctx, 0), &info), ELK_OK);
	ASSERT_EQ(info.gateway, "plc");
	ASSERT_EQ(info.gateway_unit, 1);
	c = open_client(port);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_read_holding_registers(c, 5, 3, 1, &v), ELK_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayConfigUsesTheIndexAfterTheRemotesTheContextHad)
{
	svc_t			plc = { 0 };
	svc_t			gw = { 0 };
	elk_client_options_t	o = { 0 };
	elk_client_t*	c;
	char			path[64];
	char			text[256];
	FILE*			f;
	uint16_t		v = 0;

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	DEFER(svc_stop, &gw);
	elk_create(&gw.ctx);
	o.port = 1;
	ASSERT_EQ(elk_context_add_remote(gw.ctx, "dead", &o, 1), ELK_OK);
	snprintf(text, sizeof(text), "(remote \"plc\" (port %u))\n(device \"dev-5\" (id (modbus 5)) (gateway \"plc\" (unit-id 1)))\n", plc.port);
	ASSERT_EQ(ts_temp_file(path, sizeof(path), "/tmp/elk-remote-XXXXXX"));
	DEFER(ts_defer_unlink, path);
	f = fopen(path, "wb");
	ASSERT_EQ(f != NULL);
	fputs(text, f);
	fclose(f);
	ASSERT_EQ(elk_load_config(gw.ctx, ELK_CONFIG_FILE, path), ELK_OK);
	/* The config has no (endpoint ...): the C-API endpoint below needs the device bound to it. */
	ASSERT_EQ(elk_device_add_endpoint(gw.ctx, ts_device_at(gw.ctx, 0), "ep"), ELK_OK);
	{
		elk_endpoint_options_t so = { 0 };

		gw.port = ts_free_port();
		so.id   = "ep";
		so.port = gw.port;
		ts_endpoint_create(gw.ctx, &so, &gw.endpoint);
	}
	ASSERT_EQ(gw.endpoint != NULL);
	gw.running = pthread_create(&gw.thread, NULL, svc_thread, &gw) == 0;
	ASSERT_EQ(gw.running);
	c = open_client(gw.port);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(ts_read_holding_registers(c, 5, 3, 1, &v), ELK_OK);
	ASSERT_EQ(v, 77);
}

/* One HTTP request on loopback; the whole response (head and body) in out. */
static bool
http_get(u16 port, const char* path, char* out, size_t cap)
{
	char	request[128];
	int	fd = ts_connect_loopback(port, AF_INET, 1000);
	size_t	len = 0;

	if (fd < 0)
		return false;
	snprintf(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", path);
	if (send(fd, request, strlen(request), MSG_NOSIGNAL) != (ssize_t)strlen(request))
	{
		close(fd);
		return false;
	}
	for (u64 end = os_now_ms() + 2000; os_now_ms() < end && len + 1 < cap;)
	{
		ssize_t n = recv(fd, out + len, cap - len - 1, MSG_DONTWAIT);

		if (n > 0)
			len += (size_t)n;
		else if (n == 0)
			break;
		else
			usleep(2000);
	}
	out[len] = '\0';
	close(fd);
	return len > 0;
}

TEST(RemoteStateIsOnTheMetricsAndTheControlApi)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char		text[2048];
	char		error[1024] = "";
	char		body[8192];
	u16		main_port = ts_free_port();
	u16		http_port = ts_free_port();
	elk_client_t* slave;

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	snprintf(text, sizeof(text),
		 "(remote \"plc\" (port %u) (timeout-ms 500))\n(endpoint \"ep\" (transport tcp) (port %u) (http (port %u) (control on)))\n(device \"dev-1\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f) (on-write (remote-write \"plc\" (holding 5) 3))))\n",
		 plc.port, main_port, http_port);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
	slave = open_client(main_port);
	DEFER(ts_defer_client_close, &slave);
	ASSERT_EQ(slave != NULL);

	ASSERT_EQ(http_get(http_port, "/api/remotes", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "\"name\":\"plc\",\"state\":\"starting\",\"ok\":false,\"age_ms\":null,\"sent\":0") != NULL);
	ASSERT_EQ(http_get(http_port, "/metrics", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "elk_remote_state{remote=\"plc\",state=\"starting\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_remote_state{remote=\"plc\",state=\"up\"} 0\n") != NULL);
	ASSERT_EQ(ts_write_coil(slave, 1, 0, true), ELK_OK);
	for (u64 end = os_now_ms() + 2000; os_now_ms() < end; usleep(5000))
	{
		ASSERT_EQ(http_get(http_port, "/api/remotes", body, sizeof(body)));
		if (strstr(body, "\"ok\":true") != NULL)
			break;
	}
	ASSERT_EQ(strstr(body, "\"state\":\"up\",\"ok\":true") != NULL);
	ASSERT_EQ(strstr(body, "\"ok\":true") != NULL && strstr(body, "\"sent\":1,\"ok_replies\":1,\"failed\":0") != NULL);
	ASSERT_EQ(http_get(http_port, "/metrics", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "elk_remote_up{remote=\"plc\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_remote_state{remote=\"plc\",state=\"up\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_remote_state{remote=\"plc\",state=\"down\"} 0\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_remote_reply_age_seconds{remote=\"plc\"} ") != NULL);
	ASSERT_EQ(strstr(body, "elk_remote_requests_total{remote=\"plc\",result=\"ok\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_remote_requests_total{remote=\"plc\",result=\"dropped\"} 0\n") != NULL);
}

TEST(EndpointStateIsOnTheMetricsAndTheControlApi)
{
	svc_t		primary = { 0 };
	char		text[1024];
	char		error[1024] = "";
	char		body[8192];
	u16		http_port = ts_free_port();

	snprintf(text, sizeof(text),
		 "(endpoint \"front\" (transport tcp) (port %u) (http (port %u) (control on)))\n"
		 "(device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))\n",
		 ts_free_port(), http_port);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
	{
		elk_endpoint_options_t	so = { 0 };
		const char*		back = NULL;

		ASSERT_EQ(elk_add_device(primary.ctx, &(elk_device_options_t){ .name = "dev-2", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
		ASSERT_EQ(elk_device_add_endpoint(primary.ctx, "dev-2", "back"), ELK_OK);
		so.id   = "back";
		so.port = ts_free_port();
		ASSERT_MSG(ts_endpoint_create(primary.ctx, &so, &back) == ELK_OK, "%s", elk_last_error(primary.ctx));
	}

	ASSERT_EQ(http_get(http_port, "/api/endpoints", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "\"name\":\"front\",\"state\":\"up\"") != NULL);
	ASSERT_EQ(strstr(body, "\"name\":\"back\",\"state\":\"up\"") != NULL);
	ASSERT_EQ(http_get(http_port, "/metrics", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "elk_endpoint_state{endpoint=\"front\",state=\"up\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_endpoint_state{endpoint=\"back\",state=\"up\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "elk_endpoint_state{endpoint=\"back\",state=\"stopped\"} 0\n") != NULL);
}

TEST(RemoveRemoteIsRefusedWhileAMachineOrActionNamesIt)
{
	elk_client_options_t	co  = { 0 };

	co.port = 1;
	ASSERT_EQ(elk_context_add_remote(ts_ctx, "other", &co, 1), ELK_OK);
	ASSERT_EQ(elk_context_add_remote(ts_ctx, "plc", &co, 1), ELK_OK);
	ASSERT_EQ(elk_context_add_remote(ts_ctx, "free", &co, 1), ELK_OK);
	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_TEXT, "(device \"by-action\" (id (modbus 1)) (point \"coil-0\" (id (modbus (coil 0))) readable writable (static #f)"
		" (on-write (remote-write \"plc\" (holding 5) 9))))\n"
		"(device \"by-machine\" (id (modbus 2)) (point \"holding-0\" (id (modbus (holding 0))) readable writable (static 0))"
		" (machine poll (initial run) (state run (on-tick (set! (holding 0) (remote-age-ms \"other\"))))))\n"),
		  ELK_OK);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "plc"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "remote 'plc' is used by device 'by-action'") != NULL);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "other"), ELK_ERR_INVALID);
	ASSERT_EQ(strstr(elk_last_error(ts_ctx), "remote 'other' is used by device 'by-machine'") != NULL);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "free"), ELK_OK);
	ASSERT_EQ(ts_remote_count(ts_ctx), 2);

	ASSERT_EQ(elk_remove_device(ts_ctx, "by-action"), ELK_OK);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "plc"), ELK_OK);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "other"), ELK_ERR_INVALID);
	ASSERT_EQ(elk_remove_device(ts_ctx, "by-machine"), ELK_OK);
	ASSERT_EQ(elk_remove_remote(ts_ctx, "other"), ELK_OK);
	ASSERT_EQ(ts_remote_count(ts_ctx), 0);
}

#if WITH_TLS
TEST(RemoteLoadAddsNoRemoteWhenOneCannotOpen)
{

	ASSERT_EQ(elk_load_config(ts_ctx, ELK_CONFIG_TEXT, "(remote \"a\" (port 4242))\n"
				       "(remote \"b\" (port 4243) (tls (ca-certificate \"/nonexistent.pem\")))\n" DEVICE("")),
		  ELK_ERR_CONFIG);
	ASSERT_MSG(strncmp(elk_last_error(ts_ctx), "remote 'b': ", 12) == 0, "%s", elk_last_error(ts_ctx));
	ASSERT_EQ(ts_remote_count(ts_ctx), 0);
	ASSERT_EQ(ts_device_count(ts_ctx), 0);
}
#endif
