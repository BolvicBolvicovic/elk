/* Endpoint facade: one transport-independent init/step/stop/close API, driven in-process
 * with devices built in code (no config), plus the config -> options adapter. */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#if WITH_CONFIG
#include "config/config.h"
#endif
#include "device/device.h"
#include "modbus/pdu.h"
#include "endpoint/endpoint.h"
#if WITH_CONFIG
#include "endpoint/endpoint_config.h"
#endif
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_config.h"
#include "os/os_time.h"
#include "vlib/arena.h"
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

static void
facade_close(void* endpoint)
{
	endpoint_close(endpoint);
}

/* Steps the endpoint until fd is readable. */
static bool
pump(endpoint_t* endpoint, int fd)
{
	u64 deadline = os_now_ms() + 2000;

	while (os_now_ms() < deadline)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)endpoint_step(endpoint, 1);
		if (poll(&pfd, 1, 0) > 0)
			return true;
	}
	return false;
}

static const u8 READ_HOLDING[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

TEST(ServerFacadeTcpServesOneRequestThenStops)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	dev   = ts_make_holding_device(arena, 1, 0x1234);
	endpoint_t*	s     = ARENA_PUSH_ARRAY_ALIGNED(arena, endpoint_t, 1, _Alignof(endpoint_t));
	endpoint_options_t o = {
		.transport = ELK_TRANSPORT_TCP,
		.address = "127.0.0.1",
		.port = ts_free_port(),
		.seed = 1,
		.devices = &dev,
		.device_count = 1,
	};
	u8		resp[MODBUS_MAX_PDU];
	u32		len = 0;
	int		fd;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(dev != NULL && o.port != 0);
	ASSERT_EQ(endpoint_init(s, &o), ELK_OK);
	DEFER(facade_close, s);
	ASSERT_EQ(endpoint_pty_name(s), NULL);
	fd = ts_connect_loopback(o.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(fd >= 0);
	ASSERT_EQ(ts_mbap_send(fd, 1, 7, READ_HOLDING, sizeof(READ_HOLDING)));
	ASSERT_EQ(pump(s, fd));
	ASSERT_EQ(ts_mbap_recv(fd, 1, 7, resp, &len, 1000));
	ASSERT_EQ(len == 4 && resp[0] == FC_READ_HOLDING_REGISTERS);
	ASSERT_EQ(resp[2] == 0x12 && resp[3] == 0x34);

	endpoint_stop(s);
	ASSERT_EQ(endpoint_step(s, 0), ELK_STEP_DONE);
	endpoint_close(s);
	endpoint_close(s);
	ts_defer_close_fd(&fd);

	/* The listener is gone: the port can be taken again, and a busy port reports 2. */
	ASSERT_EQ(endpoint_init(s, &o), ELK_OK);
	{
		endpoint_t other;

		ASSERT_EQ(endpoint_init(&other, &o), ELK_ERR_LISTEN);
	}
}

#ifndef _WIN32	/* fd and PTY modes do not exist on Windows */
TEST(ServerFacadeServesAnExistingFdInRtuAndAsciiModes)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	dev   = ts_make_holding_device(arena, 3, 0xABCD);
	static const elk_transport_t modes[] = { ELK_TRANSPORT_RTU_FD, ELK_TRANSPORT_ASCII_FD };

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(dev != NULL);
	for (u32 i = 0; i < 2; i++)
	{
		bool		ascii = modes[i] == ELK_TRANSPORT_ASCII_FD;
		int		pair[2];
		endpoint_t*	s = ARENA_PUSH_ARRAY_ALIGNED(arena, endpoint_t, 1, _Alignof(endpoint_t));
		endpoint_options_t o = {
			.transport = modes[i],
			.seed = 1,
			.frame_gap_ms = 2,
			.devices = &dev,
			.device_count = 1,
		};
		u8		resp[MODBUS_MAX_PDU];
		u8		addr = 0;
		u32		len = 0;
		bool		sent;

		ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
		DEFER(ts_defer_close_fd, &pair[0]);
		DEFER(ts_defer_close_fd, &pair[1]);
		o.fd = pair[1];
		ASSERT_EQ(endpoint_init(s, &o), ELK_OK);
		DEFER(facade_close, s);
		ASSERT_EQ(endpoint_pty_name(s), NULL);
		sent = ascii ? ts_ascii_send(pair[0], 3, READ_HOLDING, sizeof(READ_HOLDING), true) :
			       ts_rtu_send(pair[0], 3, READ_HOLDING, sizeof(READ_HOLDING), true);
		ASSERT_EQ(sent);
		ASSERT_EQ(pump(s, pair[0]));
		if (ascii)
			ASSERT_EQ(ts_ascii_recv_response(pair[0], &addr, resp, &len, 500, true));
		else
			ASSERT_EQ(ts_rtu_recv(pair[0], &addr, resp, &len, 500, true));
		ASSERT_EQ(addr == 3 && len == 4 && resp[2] == 0xAB && resp[3] == 0xCD);

		endpoint_stop(s);
		ASSERT_EQ(endpoint_serve(s), ELK_OK);	/* returns at once, closes */
		/* The fd stays the host's: the peer sees no EOF until the host closes it. */
		ASSERT_EQ(write(pair[1], "x", 1), 1);
	}
}
#endif

#ifndef _WIN32	/* fd and PTY modes do not exist on Windows */
TEST(ServerFacadeOpensPtyAndReportsSlaveName)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	dev   = ts_make_holding_device(arena, 1, 1);
	endpoint_t*	s     = ARENA_PUSH_ARRAY_ALIGNED(arena, endpoint_t, 1, _Alignof(endpoint_t));
	endpoint_t	other;
	endpoint_options_t o = {
		.transport = ELK_TRANSPORT_RTU_PTY,
		.stop_bits = 1,
		.devices = &dev,
		.device_count = 1,
	};
	const char*	name;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(dev != NULL);
	ASSERT_EQ(endpoint_init(s, &o), ELK_OK);
	DEFER(facade_close, s);
	name = endpoint_pty_name(s);
	ASSERT_EQ(name != NULL && (strncmp(name, "/dev/pts/", 9) == 0 || strncmp(name, "/dev/tty", 8) == 0));
	ASSERT_EQ(access(name, F_OK), 0);
	ASSERT_EQ(endpoint_step(s, 0), ELK_STEP_CONTINUE);
	endpoint_close(s);
	endpoint_close(s);
	ASSERT_EQ(endpoint_pty_name(s), NULL);

	o.transport = ELK_TRANSPORT_ASCII_DEVICE;
	o.path = "/nonexistent/elk-tty";
	o.data_bits = 8;
	ASSERT_EQ(endpoint_init(&other, &o), ELK_ERR_SERIAL);
}
#endif

TEST(ServerFacadeCheckTlsOnlyValidatesWhenEnabled)
{
	endpoint_options_t o = { .transport = ELK_TRANSPORT_TCP };
	net_tls_ctx_t	tls;

	memset(&tls, 0, sizeof(tls));
	ASSERT_EQ(endpoint_check_tls(&o, &tls));
	o.tls_enabled = true;
	o.tls.certificate = "/nonexistent/cert.pem";
	o.tls.private_key = "/nonexistent/key.pem";
	ASSERT_EQ(!endpoint_check_tls(&o, &tls));
	ASSERT_EQ(tls.error[0] != '\0');
}

#if WITH_CONFIG
TEST(ServerOptionsFromConfigMapsEachTransport)
{
	config_t	c = { 0 };
	char		err[256] = "";
	endpoint_options_t o;

	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (transport tcp) (address \"0.0.0.0\") (port 1777) (seed 9) (idle-timeout-ms 500)) (device \"dev-4\" (id (modbus 4)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))",
			    &c, err, sizeof(err)));
	o = endpoint_options_from_config(&c, 0);
	ASSERT_EQ(o.transport == ELK_TRANSPORT_TCP && o.port == 1777 && o.seed == 9);
	ASSERT_EQ(strcmp(o.address, "0.0.0.0") == 0 && o.idle_timeout_ms == 500);
	ASSERT_EQ(!o.tls_enabled && o.fd == -1);
	ASSERT_EQ(o.device_count == 1 && o.devices == c.devices && o.devices[0]->unit_id == 4);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (transport rtu-tcp) (port 1888) (baud 19200) (frame-gap-ms 7) (broadcast-execute on)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))",
			    &c, err, sizeof(err)));
	o = endpoint_options_from_config(&c, 0);
	ASSERT_EQ(o.transport == ELK_TRANSPORT_RTU_TCP && o.port == 1888 && o.baud == 19200);
	ASSERT_EQ(o.frame_gap_ms == 7 && o.broadcast_execute);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (transport rtu-device) (path \"/dev/ttyS9\") (baud 9600) (parity even) (stop-bits 2) (strict-t15 on)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))", &c, err, sizeof(err)));
	o = endpoint_options_from_config(&c, 0);
	ASSERT_EQ(o.transport == ELK_TRANSPORT_RTU_DEVICE && strcmp(o.path, "/dev/ttyS9") == 0);
	ASSERT_EQ(o.baud == 9600 && o.parity == PARITY_EVEN && o.stop_bits == 2 && o.strict_t15);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (transport ascii-device) (path \"/dev/ttyS8\") (data-bits 7) (parity even)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))", &c, err, sizeof(err)));
	o = endpoint_options_from_config(&c, 0);
	ASSERT_EQ(o.transport == ELK_TRANSPORT_ASCII_DEVICE && o.data_bits == 7 && o.parity == PARITY_EVEN);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (transport ascii-tcp) (port 1999)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0))) readable writable))",
			    &c, err, sizeof(err)));
	o = endpoint_options_from_config(&c, 0);
	ASSERT_EQ(o.transport == ELK_TRANSPORT_ASCII_TCP && o.port == 1999);
}
#endif
