/* Remotes: (remote ...) config, the remote-* statements and expressions in actions and machines,
 * and the runtime that talks to a real PLC (here a second library server on its own thread)
 * without ever blocking the slave side. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "config/config.h"
#include "mogbus.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_config.h"
#include <pthread.h>
#include <sys/socket.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

typedef struct svc_t svc_t;

/** @brief A context with one server stepped on its own thread. */
struct svc_t
{
	mogbus_t*		ctx;
	mogbus_server_t*	server;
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
		(void)mogbus_server_step(s->server, 200);	/* long: only a remote reply can end it early */
	return NULL;
}

static bool
add_point(mogbus_device_t* dev, mogbus_space_t space, uint32_t address, double value)
{
	mogbus_point_t p = { .space = space, .address = address,
			     .type = space == MOGBUS_COIL || space == MOGBUS_DISCRETE ? MOGBUS_TYPE_BOOL : MOGBUS_TYPE_U16,
			     .value = value };

	return mogbus_device_add_point(dev, &p) == MOGBUS_OK;
}

/* The PLC: holding 3 = 77, holding 5 = 0, input 3 = 1234, coil 4 = off, discrete 2 = on. */
static bool
plc_start(svc_t* s, bool serve)
{
	mogbus_device_t*	dev;
	mogbus_server_options_t	o = mogbus_server_options_defaults();

	memset(s, 0, sizeof(*s));
	s->port = ts_free_port();
	mogbus_create(&s->ctx);
	if (!s->ctx || !s->port)
		return false;
	mogbus_add_device(s->ctx, 1, "plc", &dev);
	if (!dev ||
	    !add_point(dev, MOGBUS_HOLDING, 3, 77) ||
	    !add_point(dev, MOGBUS_HOLDING, 5, 0) ||
	    !add_point(dev, MOGBUS_INPUT, 3, 1234) ||
	    !add_point(dev, MOGBUS_COIL, 4, 0) ||
	    !add_point(dev, MOGBUS_DISCRETE, 2, 1))
		return false;
	o.port = s->port;
	mogbus_server_create(s->ctx, &o, &s->server);
	if (!s->server)
		return false;
	if (serve)
		s->running = pthread_create(&s->thread, NULL, svc_thread, s) == 0;
	return !serve || s->running;
}

/* Loads `text` as a config of a new context and serves its first server. */
static bool
main_start(svc_t* s, const char* text, char* error, size_t error_cap)
{
	char	path[64];
	FILE*	f;

	memset(s, 0, sizeof(*s));
	mogbus_create(&s->ctx);
	if (!s->ctx ||
	    !ts_temp_file(path, sizeof(path), "/tmp/mogbus-remote-XXXXXX") ||
	    !(f = fopen(path, "wb")))
		return false;
	fputs(text, f);
	fclose(f);
	if (mogbus_load_config(s->ctx, path) != MOGBUS_OK)
	{
		snprintf(error, error_cap, "%s", mogbus_last_error(s->ctx));
		unlink(path);
		return false;
	}
	unlink(path);
	mogbus_server_create_from_config(s->ctx, &s->server);
	if (!s->server)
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
	if (s->server)
		mogbus_server_close(s->server);
	if (s->ctx)
		mogbus_destroy(s->ctx);
	memset(s, 0, sizeof(*s));
}

static mogbus_client_t*
open_client(u16 port)
{
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c = NULL;

	o.port       = port;
	o.timeout_ms = 2000;
	mogbus_client_open(&o, &c);
	return c;
}

static bool
holding_is(mogbus_client_t* c, uint16_t address, uint16_t want, u32 within_ms)
{
	for (u64 end = os_now_ms() + within_ms;; usleep(5000))
	{
		uint16_t v = 0xFFFF;

		if (mogbus_client_read_holding_registers(c, 1, address, 1, &v) == MOGBUS_OK && v == want)
			return true;
		if (os_now_ms() > end)
			return false;
	}
}

static bool
coil_is(mogbus_client_t* c, uint16_t address, bool want, u32 within_ms)
{
	for (u64 end = os_now_ms() + within_ms;; usleep(5000))
	{
		uint8_t v = 2;

		if (mogbus_client_read_coils(c, 1, address, 1, &v) == MOGBUS_OK && v == want)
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
#define DEVICE(body)	"(device (unit-id 1) (holding 0 (static 0)) (coil 0 (static #f)) " body ")"

TEST(RemoteConfigIsRead)
{
	static config_t	c;
	char		e[1024] = "";

	memset(&c, 0, sizeof(c));
	/* Declared after the device that uses it: remotes are read first. */
	ASSERT_EQ(ts_load_config_text(DEVICE("(coil 1 (static #f) (on-write (remote-write \"b\" (holding 1) 2)))")
			    "(remote \"a\" (mode udp) (host \"10.0.0.7\") (port 502) (unit-id 9) (timeout-ms 250) (retries 2)"
			    " (byte-timeout-ms 40))\n"
			    "(remote \"b\" (mode rtu-device) (path \"/dev/ttyUSB0\") (baud 19200) (parity even) (stop-bits 2))\n",
			    &c, e, sizeof(e)));
	ASSERT_EQ(c.remote_count == 2 && c.remote_base == 0);
	ASSERT_EQ(strcmp(c.remotes[0].name, "a") == 0 && c.remotes[0].mode == MOGBUS_MODE_UDP);
	ASSERT_EQ(strcmp(c.remotes[0].host, "10.0.0.7") == 0 && c.remotes[0].port == 502 && c.remotes[0].unit_id == 9);
	ASSERT_EQ(c.remotes[0].timeout_ms == 250 && c.remotes[0].retries == 2 && c.remotes[0].byte_timeout_ms == 40);
	ASSERT_EQ(c.remotes[1].mode == MOGBUS_MODE_RTU_DEVICE && strcmp(c.remotes[1].path, "/dev/ttyUSB0") == 0);
	ASSERT_EQ(c.remotes[1].baud == 19200 && c.remotes[1].parity == PARITY_EVEN && c.remotes[1].stop_bits == 2);
	ASSERT_EQ(c.remotes[1].unit_id == 1 && c.remotes[1].timeout_ms == 1000 && c.remotes[1].retries == 0);
}

TEST(RemoteConfigRs485)
{
	{
		static config_t	cfg;
		char		err[1024] = "";

		memset(&cfg, 0, sizeof(cfg));
		ASSERT_EQ(ts_load_config_text(DEVICE("")
				    "(remote \"a\" (mode rtu-device) (path \"/dev/ttyUSB0\") (rs485 kernel) (rts-active low)"
				    " (rts-delay-before-us 2000) (rts-delay-after-us 3000))\n"
				    "(remote \"b\" (mode ascii-device) (path \"/dev/ttyUSB1\"))\n"
				    "(remote \"c\" (mode rtu-device) (path \"/dev/ttyUSB2\") (rs485 rts) (rts-delay-after-us 750))\n",
				    &cfg, err, sizeof(err)));
		ASSERT_EQ(cfg.remotes[0].rs485.mode, RS485_KERNEL);
		ASSERT_EQ(cfg.remotes[0].rs485.rts_active_low, true);
		ASSERT_EQ(cfg.remotes[0].rs485.delay_before_us, 2000);
		ASSERT_EQ(cfg.remotes[0].rs485.delay_after_us, 3000);
		ASSERT_EQ(cfg.remotes[1].rs485.mode, RS485_OFF);
		ASSERT_EQ(cfg.remotes[1].rs485.rts_active_low, false);
		ASSERT_EQ(cfg.remotes[2].rs485.mode, RS485_RTS);
		ASSERT_EQ(cfg.remotes[2].rs485.delay_after_us, 750);
	}

	EXPECT_ERROR("(remote \"plc\" (port 1) (rs485 kernel))\n" DEVICE(""), "rs485 is not valid in tcp mode");
	EXPECT_ERROR("(remote \"plc\" (mode udp) (port 1) (rts-active low))\n" DEVICE(""), "rts-active is not valid in udp mode");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-device) (path \"/dev/x\") (rs485 auto))\n" DEVICE(""), "expected one of: off, kernel, rts");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-device) (path \"/dev/x\") (rts-delay-after-us 100001))\n" DEVICE(""), "rts-delay-after-us");
}

TEST(RemoteConfigErrors)
{
	EXPECT_ERROR("(remote)\n" DEVICE(""), "expected (remote \"NAME\"");
	EXPECT_ERROR("(remote plc (port 1))\n" DEVICE(""), "expected (remote \"NAME\"");
	EXPECT_ERROR("(remote \"a b\" (port 1))\n" DEVICE(""), "name 'a b' must be");
	EXPECT_ERROR(REMOTE REMOTE DEVICE(""), "declared more than once");
	EXPECT_ERROR("(remote \"plc\")\n" DEVICE(""), "a port is required");
	EXPECT_ERROR("(remote \"plc\" (port 1) (mode ftp))\n" DEVICE(""), "expected one of");
	EXPECT_ERROR("(remote \"plc\" (port 1) (bogus 1))\n" DEVICE(""), "bogus");
	EXPECT_ERROR("(remote \"plc\" (port 1) (host \"plc.example\"))\n" DEVICE(""), "must be an IP address");
	EXPECT_ERROR("(remote \"plc\" (port 1) (path \"/dev/x\"))\n" DEVICE(""), "path is not valid in tcp mode");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-device))\n" DEVICE(""), "needs (path");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-device) (path \"/dev/x\") (port 1))\n" DEVICE(""), "port is not valid in rtu-device mode");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-device) (path \"/dev/x\") (data-bits 7))\n" DEVICE(""), "8 data bits");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-device) (path \"/dev/x\") (baud 1234))\n" DEVICE(""), "standard termios rate");
	EXPECT_ERROR("(remote \"plc\" (mode udp) (port 1) (tls (ca-certificate \"x\")))\n" DEVICE(""), "tls");
	EXPECT_ERROR("(remote \"plc\" (port 1) (unit-id 0))\n" DEVICE(""), "unit-id");
	EXPECT_ERROR("(remote \"plc\" (mode rtu-tcp) (port 1) (unit-id 248))\n" DEVICE(""), "unit-id");
	EXPECT_ERROR("(remote \"plc\" (port 1) (retries 11))\n" DEVICE(""), "retries");
	EXPECT_ERROR("(remote \"plc\" (port 1) (timeout-ms 0))\n" DEVICE(""), "timeout-ms");
	EXPECT_ERROR(REMOTE "(remote \"a\" (port 1))(remote \"b\" (port 1))(remote \"c\" (port 1))(remote \"d\" (port 1))"
		     "(remote \"e\" (port 1))(remote \"f\" (port 1))(remote \"g\" (port 1))(remote \"h\" (port 1))\n"
		     DEVICE(""), "too many (remote ...) forms");
}

TEST(RemoteStatementErrors)
{
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write \"nope\" (holding 1) 1)))"),
		     "unknown remote 'nope'");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write plc (holding 1) 1)))"),
		     "named by a string");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write \"plc\" (input 1) 1)))"),
		     "only be written at a coil or a holding register");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write \"plc\" (coil 1) 1)))"),
		     "must be a boolean");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write \"plc\" (holding 1) #t)))"),
		     "must be a number");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write \"plc\" (holding 1))))"),
		     "expected (remote-write");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-write \"plc\" (holding 1) 1 (unit 0))))"),
		     "(unit N)");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-read \"plc\" (input 1) (holding 1))))"),
		     "expected (into TARGET)");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-read \"plc\" (coil 1) (into (holding 1)))))"),
		     "reads a boolean");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-read \"plc\" (input 1) (into (holding 9)))))"),
		     "into target must name the first address of a configured point");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (remote-read \"plc\" (input 1) (into nope))))"),
		     "unknown variable name");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (set! self (remote-ok? \"plc\"))))"),
		     "assignment value has the wrong type");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (set! self (remote-age-ms \"x\"))))"),
		     "unknown remote 'x'");
	EXPECT_ERROR(REMOTE DEVICE("(holding 1 (static 0) (on-write (set! self (remote-ok?))))"),
		     "expected (remote-ok? \"REMOTE\")");
	/* A machine owns the into target: it cannot also be the target of an action. */
	EXPECT_ERROR(REMOTE DEVICE("(holding 2 (static 0)) (holding 3 (static 0) (on-read (remote-read \"plc\" (input 1) (into (holding 2)))))"
				   "(machine m (initial a) (state a (on-tick (set! (holding 2) 1))))"),
		     "driven by a machine");
}

TEST(RemoteStatementsCompileInActionsDefinedActionsAndMachines)
{
	static config_t	c;
	char		e[1024] = "";

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text(REMOTE
			    "(define-action ping (remote-write \"plc\" (coil 2) #t (unit 3)))\n"
			    DEVICE("(coil 1 (static #f) (on-write (ping)))"
				   "(holding 2 (static 0) (on-read (var n 0)"
				   "   (remote-read \"plc\" (input 4) (into n))"
				   "   (set! self (if (remote-ok? \"plc\") n (remote-age-ms \"plc\")))))"
				   "(holding 3 (static 0))(holding 4 (static 0))"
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
		 "(remote \"plc\" (host \"127.0.0.1\") (port %u) (unit-id 1) %s)\n"
		 "(server (mode tcp) (port %u))\n"
		 "(device (unit-id 1)\n"
		 "  (coil 0 (static #f)\n"
		 "    (on-write (when self\n"
		 "      (remote-write \"plc\" (holding 5) 1)\n"
		 "      (remote-write \"plc\" (coil 4) #t)\n"
		 "      (remote-read \"plc\" (input 3) (into (holding 7)))\n"
		 "      (remote-read \"plc\" (discrete 2) (into (coil 6))))))\n"
		 "  (coil 6 (static #f))\n"
		 "  (holding 7 (static 0))\n"
		 "  (coil 2 (static #f) (on-read (set! self (remote-ok? \"plc\"))))\n"
		 "  (holding 9 (static 0) (on-read (set! self (min 60000 (remote-age-ms \"plc\"))))))\n",
		 plc_port, options, main_port);
}

TEST(RemoteWriteAndReadReachThePlc)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	mogbus_client_t*	slave;
	mogbus_client_t*	direct;
	mogbus_remote_info_t	info;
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
	ASSERT_EQ(mogbus_remote_count(primary.ctx), 1);

	start = os_now_ms();
	ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
	ASSERT_EQ(os_now_ms() - start < 150);		/* the slave answered without waiting for the PLC */
	ASSERT_EQ(holding_is(direct, 5, 1, 2000));	/* remote-write */
	ASSERT_EQ(coil_is(direct, 4, true, 2000));
	ASSERT_EQ(holding_is(slave, 7, 1234, 2000));	/* remote-read into a point */
	ASSERT_EQ(coil_is(slave, 6, true, 2000));
	ASSERT_EQ(coil_is(slave, 2, true, 2000));	/* remote-ok? */
	ASSERT_EQ(holding_is(slave, 9, 0, 0) || coil_is(slave, 2, true, 0));

	ASSERT_EQ(mogbus_remote_info(primary.ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.ok && info.has_replied && info.sent == 4 && info.replied == 4 && info.failed == 0);
	ASSERT_EQ(info.dropped == 0 && info.queued == 0 && info.last_error[0] == '\0');
	ASSERT_EQ(strcmp(info.name, "plc") == 0 && info.unit_id == 1);
	ASSERT_EQ((void*)strstr(info.endpoint, "tcp 127.0.0.1:"), info.endpoint);

}

/* What the on-write action of config_text() does for coil 0, from a written hook of a code-built device. */
static void
forward_coil(void* user, mogbus_device_t* dev, const mogbus_access_t* access)
{
	mogbus_t* ctx = user;

	if (access->space != MOGBUS_COIL ||
	    access->address != 0 ||
	    !access->values[0])
		return;
	(void)mogbus_remote_write(ctx, "plc", 0, MOGBUS_HOLDING, 5, 1);
	(void)mogbus_remote_write(ctx, "plc", 0, MOGBUS_COIL, 4, 1);
	(void)mogbus_remote_read(ctx, "plc", 0, MOGBUS_INPUT, 3, dev, MOGBUS_HOLDING, 7);
	(void)mogbus_remote_read(ctx, "plc", 0, MOGBUS_DISCRETE, 2, dev, MOGBUS_COIL, 6);
}

TEST(RemoteHostRequestsFromAHookReachThePlc)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	mogbus_client_options_t	ro = mogbus_client_options_defaults();
	mogbus_server_options_t	so = mogbus_server_options_defaults();
	mogbus_device_t*	dev = NULL;
	mogbus_client_t*	slave;
	mogbus_client_t*	direct;
	mogbus_remote_info_t	info;
	u64			start;

	DEFER(svc_stop, &plc);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(plc_start(&plc, true));
	ASSERT_EQ(mogbus_create(&primary.ctx), MOGBUS_OK);
	ro.port       = plc.port;
	ro.timeout_ms = 500;
	ASSERT_EQ(mogbus_context_add_remote(primary.ctx, "plc", &ro, 1), MOGBUS_OK);
	ASSERT_EQ(mogbus_add_device(primary.ctx, 1, "main", &dev), MOGBUS_OK);
	ASSERT_EQ(add_point(dev, MOGBUS_COIL, 0, 0) && add_point(dev, MOGBUS_COIL, 6, 0) &&
		  add_point(dev, MOGBUS_HOLDING, 7, 0));
	ASSERT_EQ(mogbus_device_set_written_hook(dev, forward_coil, primary.ctx), MOGBUS_OK);
	primary.port = ts_free_port();
	so.port      = primary.port;
	ASSERT_EQ(primary.port != 0 && mogbus_server_create(primary.ctx, &so, &primary.server) == MOGBUS_OK);
	primary.running = pthread_create(&primary.thread, NULL, svc_thread, &primary) == 0;
	ASSERT_EQ(primary.running);
	slave  = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	direct = open_client(plc.port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(slave != NULL && direct != NULL);

	start = os_now_ms();
	ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
	ASSERT_EQ(os_now_ms() - start < 150);		/* the hook queued, it did not wait for the PLC */
	ASSERT_EQ(holding_is(direct, 5, 1, 2000));
	ASSERT_EQ(coil_is(direct, 4, true, 2000));
	ASSERT_EQ(holding_is(slave, 7, 1234, 2000));
	ASSERT_EQ(coil_is(slave, 6, true, 2000));
	ASSERT_EQ(mogbus_remote_info(primary.ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.ok && info.sent == 4 && info.replied == 4 && info.failed == 0);
}

TEST(RemoteUnreachableNeverBlocksTheSlave)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	mogbus_client_t*	slave;
	mogbus_remote_info_t	info;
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

		ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
		ASSERT_EQ(mogbus_client_read_coils(slave, 1, 2, 1, &coil) == MOGBUS_OK && coil == 0);
		ASSERT_EQ(mogbus_client_read_holding_registers(slave, 1, 9, 1, &age), MOGBUS_OK);
		if (os_now_ms() - t > worst)
			worst = os_now_ms() - t;
	}
	ASSERT_EQ(worst < 200);	/* three slave requests per round; the PLC's 3 s timeout never shows */

	ASSERT_EQ(mogbus_remote_info(primary.ctx, "plc", &info), MOGBUS_OK);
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
	mogbus_client_t*	slave;
	mogbus_client_t*	direct;
	mogbus_remote_info_t	info;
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
	ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
	for (end = os_now_ms() + 2000; os_now_ms() < end;)
	{
		if (mogbus_remote_info(primary.ctx, "plc", &info) == MOGBUS_OK && info.failed >= 4)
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
		mogbus_device_t*	dev;
		mogbus_server_options_t	o = mogbus_server_options_defaults();

		mogbus_create(&plc.ctx);
		mogbus_add_device(plc.ctx, 1, "plc", &dev);
		ASSERT_EQ(dev && add_point(dev, MOGBUS_HOLDING, 5, 0) && add_point(dev, MOGBUS_COIL, 4, 0) &&
			  add_point(dev, MOGBUS_INPUT, 3, 1234) && add_point(dev, MOGBUS_DISCRETE, 2, 1));
		o.port = plc_port;
		mogbus_server_create(plc.ctx, &o, &plc.server);
		ASSERT_EQ(plc.server != NULL);
		plc.running = pthread_create(&plc.thread, NULL, svc_thread, &plc) == 0;
		ASSERT_EQ(plc.running);
	}
	direct = open_client(plc_port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(direct != NULL);
	ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
	ASSERT_EQ(holding_is(direct, 5, 1, 2000));
	ASSERT_EQ(coil_is(slave, 2, true, 2000));
}

TEST(RemoteMachineReadsIntoAVariableAndAPoint)
{
	svc_t			plc = { 0 };
	svc_t			primary = { 0 };
	char			text[2048];
	char			error[1024] = "";
	mogbus_client_t*	slave;
	u16			main_port = ts_free_port();

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	snprintf(text, sizeof(text),
		 "(remote \"plc\" (port %u))\n"
		 "(server (mode tcp) (port %u))\n"
		 "(device (unit-id 1)\n"
		 "  (holding 0 (static 0))\n"
		 "  (holding 1 (static 0))\n"
		 "  (coil 0 (static #f))\n"
		 "  (machine poll (initial run) (var seen 0)\n"
		 "    (state run (on-tick (remote-read \"plc\" (input 3) (into seen))\n"
		 "                        (remote-read \"plc\" (holding 3) (into (holding 1)))\n"
		 "                        (set! (holding 0) seen)\n"
		 "                        (set! (coil 0) (remote-ok? \"plc\"))))))\n",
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
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	slave;
	mogbus_client_t*	direct;
	mogbus_server_options_t	so = mogbus_server_options_defaults();
	char			path[64];
	FILE*			f;
	char			text[512];

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	DEFER(svc_stop, &primary);
	mogbus_create(&primary.ctx);
	o.port = plc.port;
	ASSERT_EQ(mogbus_context_add_remote(primary.ctx, "plc", &o, 1), MOGBUS_OK);
	snprintf(text, sizeof(text),
		 "(device (unit-id 1) (coil 0 (static #f) (on-write (remote-write \"plc\" (holding 5) 9))))\n");
	ASSERT_EQ(ts_temp_file(path, sizeof(path), "/tmp/mogbus-remote-XXXXXX"));
	DEFER(ts_defer_unlink, path);
	f = fopen(path, "wb");
	ASSERT_EQ(f != NULL);
	fputs(text, f);
	fclose(f);
	ASSERT_EQ(mogbus_load_config(primary.ctx, path), MOGBUS_OK);
	/* A file may not declare the name again. */
	f = fopen(path, "wb");
	fputs("(remote \"plc\" (port 1))\n(device (unit-id 2))\n", f);
	fclose(f);
	ASSERT_EQ(mogbus_load_config(primary.ctx, path), MOGBUS_ERR_CONFIG);
	ASSERT_EQ(strstr(mogbus_last_error(primary.ctx), "declared more than once") != NULL);

	primary.port = ts_free_port();
	so.port      = primary.port;
	mogbus_server_create(primary.ctx, &so, &primary.server);
	ASSERT_EQ(primary.server != NULL);
	primary.running = pthread_create(&primary.thread, NULL, svc_thread, &primary) == 0;
	ASSERT_EQ(primary.running);
	slave  = open_client(primary.port);
	DEFER(ts_defer_client_close, &slave);
	direct = open_client(plc.port);
	DEFER(ts_defer_client_close, &direct);
	ASSERT_EQ(slave != NULL && direct != NULL);
	ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
	ASSERT_EQ(holding_is(direct, 5, 9, 2000));
}

TEST(GatewayConfigIsRead)
{
	static config_t	c;
	char		e[1024] = "";

	memset(&c, 0, sizeof(c));
	/* The remote may be declared after the device; the second form sets the upstream unit. */
	ASSERT_EQ(ts_load_config_text("(device (unit-id 1) (name \"a\") (gateway \"b\" (unit-id 7)))\n"
				      "(device (unit-id 2) (gateway \"a\") (note \"x\") (fault (kind delay) (delay-ms 5)))\n"
				      "(remote \"a\" (port 1))(remote \"b\" (port 2))\n", &c, e, sizeof(e)));
	ASSERT_EQ(c.device_count, 2);
	ASSERT_EQ(c.devices[0]->gateway && c.devices[0]->gateway_remote == 1 && c.devices[0]->gateway_unit == 7);
	ASSERT_EQ(c.devices[1]->gateway && c.devices[1]->gateway_remote == 0 && c.devices[1]->gateway_unit == 0);
	ASSERT_EQ(c.devices[0]->point_count, 0);
}

TEST(GatewayConfigErrors)
{
	EXPECT_ERROR("(device (unit-id 1) (gateway \"nope\"))", "unknown remote 'nope'");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway plc))", "expected (gateway");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway))", "expected (gateway");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\" (unit-id 256)))", "unit-id");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\" (unit-id -1)))", "unit-id");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\" (port 1)))", "unknown option 'port'");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\") (gateway \"plc\"))", "gateway is given more than once");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\") (holding 0 (static 0)))", "cannot also have");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (coil 0 (static #f)) (gateway \"plc\"))", "cannot also have");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\") (function-code #x41 (echo)))", "cannot also have");
	EXPECT_ERROR(REMOTE "(device (unit-id 1) (gateway \"plc\") (machine m (initial a) (state a)))", "cannot also have");
}

TEST(GatewayDeviceFromAConfigForwardsToTheRemote)
{
	svc_t			plc = { 0 };
	svc_t			gw = { 0 };
	mogbus_client_t*	c;
	mogbus_device_info_t	info;
	u16			port;
	char			text[512];
	char			error[256] = "";
	uint16_t		v = 0;

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	DEFER(svc_stop, &gw);
	port = ts_free_port();
	snprintf(text, sizeof(text),
		 "(remote \"plc\" (host \"127.0.0.1\") (port %u) (timeout-ms 1000))\n"
		 "(server (mode tcp) (port %u))\n"
		 "(device (unit-id 5) (name \"front\") (gateway \"plc\" (unit-id 1)))\n",
		 plc.port, port);
	ASSERT_MSG(main_start(&gw, text, error, sizeof(error)), "%s", error);
	ASSERT_EQ(mogbus_device_info(mogbus_device_at(gw.ctx, 0), &info));
	ASSERT_EQ(info.gateway, "plc");
	ASSERT_EQ(info.gateway_unit, 1);
	c = open_client(port);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(mogbus_client_read_holding_registers(c, 5, 3, 1, &v), MOGBUS_OK);
	ASSERT_EQ(v, 77);
}

TEST(GatewayConfigUsesTheIndexAfterTheRemotesTheContextHad)
{
	svc_t			plc = { 0 };
	svc_t			gw = { 0 };
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_client_t*	c;
	char			path[64];
	char			text[256];
	FILE*			f;
	uint16_t		v = 0;

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	DEFER(svc_stop, &gw);
	mogbus_create(&gw.ctx);
	o.port = 1;
	ASSERT_EQ(mogbus_context_add_remote(gw.ctx, "dead", &o, 1), MOGBUS_OK);
	snprintf(text, sizeof(text), "(remote \"plc\" (port %u))\n(device (unit-id 5) (gateway \"plc\" (unit-id 1)))\n", plc.port);
	ASSERT_EQ(ts_temp_file(path, sizeof(path), "/tmp/mogbus-remote-XXXXXX"));
	DEFER(ts_defer_unlink, path);
	f = fopen(path, "wb");
	ASSERT_EQ(f != NULL);
	fputs(text, f);
	fclose(f);
	ASSERT_EQ(mogbus_load_config(gw.ctx, path), MOGBUS_OK);
	{
		mogbus_server_options_t so = mogbus_server_options_defaults();

		gw.port = ts_free_port();
		so.port = gw.port;
		mogbus_server_create(gw.ctx, &so, &gw.server);
	}
	ASSERT_EQ(gw.server != NULL);
	gw.running = pthread_create(&gw.thread, NULL, svc_thread, &gw) == 0;
	ASSERT_EQ(gw.running);
	c = open_client(gw.port);
	DEFER(ts_defer_client_close, &c);
	ASSERT_EQ(c != NULL);
	ASSERT_EQ(mogbus_client_read_holding_registers(c, 5, 3, 1, &v), MOGBUS_OK);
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
	mogbus_client_t* slave;

	DEFER(svc_stop, &plc);
	ASSERT_EQ(plc_start(&plc, true));
	snprintf(text, sizeof(text),
		 "(remote \"plc\" (port %u) (timeout-ms 500))\n"
		 "(server (mode tcp) (port %u) (http (port %u) (control on)))\n"
		 "(device (unit-id 1) (coil 0 (static #f) (on-write (remote-write \"plc\" (holding 5) 3))))\n",
		 plc.port, main_port, http_port);
	DEFER(svc_stop, &primary);
	ASSERT_EQ(main_start(&primary, text, error, sizeof(error)));
	slave = open_client(main_port);
	DEFER(ts_defer_client_close, &slave);
	ASSERT_EQ(slave != NULL);

	ASSERT_EQ(http_get(http_port, "/api/remotes", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "\"name\":\"plc\",\"ok\":false,\"age_ms\":null,\"sent\":0") != NULL);
	ASSERT_EQ(mogbus_client_write_coil(slave, 1, 0, true), MOGBUS_OK);
	for (u64 end = os_now_ms() + 2000; os_now_ms() < end; usleep(5000))
	{
		ASSERT_EQ(http_get(http_port, "/api/remotes", body, sizeof(body)));
		if (strstr(body, "\"ok\":true") != NULL)
			break;
	}
	ASSERT_EQ(strstr(body, "\"ok\":true") != NULL && strstr(body, "\"sent\":1,\"ok_replies\":1,\"failed\":0") != NULL);
	ASSERT_EQ(http_get(http_port, "/metrics", body, sizeof(body)));
	ASSERT_EQ(strstr(body, "mogbus_remote_up{remote=\"plc\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "mogbus_remote_reply_age_seconds{remote=\"plc\"} ") != NULL);
	ASSERT_EQ(strstr(body, "mogbus_remote_requests_total{remote=\"plc\",result=\"ok\"} 1\n") != NULL);
	ASSERT_EQ(strstr(body, "mogbus_remote_requests_total{remote=\"plc\",result=\"dropped\"} 0\n") != NULL);
}
