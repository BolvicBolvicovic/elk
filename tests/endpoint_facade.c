/* Endpoint facade: one transport-independent init/step/stop/close API, driven in-process
 * with devices built in code (no config), plus the config -> options adapter. */
#define _GNU_SOURCE
#include "util/step.h"
#include "vtest.h"
#include "build_config.h"
#if WITH_CONFIG
#include "config/config.h"
#endif
#include "device/device.h"
#include "modbus/pdu.h"
#include "endpoint/endpoint.h"
#if WITH_CONFIG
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

TEST(EndpointFacadeTcpServesOneRequestThenStops)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	dev   = ts_make_holding_device(arena, 1, 0x1234);
	endpoint_t*	s     = ARENA_PUSH_ARRAY_ALIGNED(arena, endpoint_t, 1, _Alignof(endpoint_t));
	endpoint_options_t o = {
		.transport = XPORT_TCP,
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
	ASSERT_EQ(o.port != 0);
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
	ASSERT_EQ(endpoint_step(s, 0), STEP_DONE);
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
TEST(EndpointFacadeServesAnExistingFdInRtuAndAsciiModes)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	dev   = ts_make_holding_device(arena, 3, 0xABCD);
	static const transport_t modes[] = { XPORT_RTU_FD, XPORT_ASCII_FD };

	DEFER(ts_defer_arena_release, &arena);
	for (u32 i = 0; i < 2; i++)
	{
		bool		ascii = modes[i] == XPORT_ASCII_FD;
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
TEST(EndpointFacadeOpensPtyAndReportsSlaveName)
{
	arena_t*	arena = ARENA_ALLOC();
	device_t*	dev   = ts_make_holding_device(arena, 1, 1);
	endpoint_t*	s     = ARENA_PUSH_ARRAY_ALIGNED(arena, endpoint_t, 1, _Alignof(endpoint_t));
	endpoint_t	other;
	endpoint_options_t o = {
		.transport = XPORT_RTU_PTY,
		.stop_bits = 1,
		.devices = &dev,
		.device_count = 1,
	};
	const char*	name;

	DEFER(ts_defer_arena_release, &arena);
	ASSERT_EQ(endpoint_init(s, &o), ELK_OK);
	DEFER(facade_close, s);
	name = endpoint_pty_name(s);
	ASSERT_EQ(name != NULL && (strncmp(name, "/dev/pts/", 9) == 0 || strncmp(name, "/dev/tty", 8) == 0));
	ASSERT_EQ(access(name, F_OK), 0);
	ASSERT_EQ(endpoint_step(s, 0), STEP_CONTINUE);
	endpoint_close(s);
	endpoint_close(s);
	ASSERT_EQ(endpoint_pty_name(s), NULL);

	o.transport = XPORT_ASCII_DEVICE;
	o.path = "/nonexistent/elk-tty";
	o.data_bits = 8;
	ASSERT_EQ(endpoint_init(&other, &o), ELK_ERR_SERIAL);
}
#endif

TEST(EndpointFacadeCheckTlsOnlyValidatesWhenEnabled)
{
	endpoint_options_t o = { .transport = XPORT_TCP };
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
	elk_endpoint_t o;

	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (address \"0.0.0.0\") (port 1777) (seed 9) (idle-timeout-ms 500)) (device \"dev-4\" (id (modbus 4)) (point \"holding-0\" (id (modbus (holding 0)))))",
			    &c, err, sizeof(err)));
	o = c.endpoints[0].options;
	ASSERT_EQ(o.link.kind == ELK_LINK_TCP && o.framing == ELK_FRAMING_MODBUS_MBAP && o.link.tcp.port == 1777 && o.seed == 9);
	ASSERT_EQ(strcmp(o.link.tcp.address, "0.0.0.0") == 0 && o.link.tcp.idle_timeout_ms == 500);
	ASSERT_EQ(!o.link.tcp.tls.enabled);
	ASSERT_EQ(c.device_count == 1 && c.devices[0]->unit_id == 4);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (modbus rtu (baud 19200) (frame-gap-ms 7) (broadcast-execute on)) (port 1888)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
			    &c, err, sizeof(err)));
	o = c.endpoints[0].options;
	ASSERT_EQ(o.link.kind == ELK_LINK_TCP && o.framing == ELK_FRAMING_MODBUS_RTU && o.link.tcp.port == 1888 && o.modbus.baud == 19200);
	ASSERT_EQ(o.modbus.frame_gap_ms == 7 && o.modbus.broadcast_execute);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (link serial) (modbus rtu (strict-t15 on)) (path \"/dev/ttyS9\") (baud 9600) (parity even) (stop-bits 2)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))", &c, err, sizeof(err)));
	o = c.endpoints[0].options;
	ASSERT_EQ(o.link.kind == ELK_LINK_SERIAL && o.framing == ELK_FRAMING_MODBUS_RTU && strcmp(o.link.serial.path, "/dev/ttyS9") == 0);
	ASSERT_EQ(o.link.serial.baud == 9600 && o.link.serial.parity == ELK_PARITY_EVEN && o.link.serial.stop_bits == 2 && o.modbus.strict_t15);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (link serial) (modbus ascii) (path \"/dev/ttyS8\") (data-bits 7) (parity even)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))", &c, err, sizeof(err)));
	o = c.endpoints[0].options;
	ASSERT_EQ(o.link.kind == ELK_LINK_SERIAL && o.framing == ELK_FRAMING_MODBUS_ASCII && o.link.serial.data_bits == 7 && o.link.serial.parity == ELK_PARITY_EVEN);

	memset(&c, 0, sizeof(c));
	ASSERT_EQ(ts_load_config_text("(endpoint \"ep\" (modbus ascii) (port 1999)) (device \"dev-1\" (id (modbus 1)) (point \"holding-0\" (id (modbus (holding 0)))))",
			    &c, err, sizeof(err)));
	o = c.endpoints[0].options;
	ASSERT_EQ(o.link.kind == ELK_LINK_TCP && o.framing == ELK_FRAMING_MODBUS_ASCII && o.link.tcp.port == 1999);
}
#endif

TEST(TransportTableNamesEveryPair)
{
	ASSERT_EQ(transport_name(XPORT_TCP), "tcp");
	ASSERT_EQ(transport_name(XPORT_RTU_DEVICE), "rtu-device");
	ASSERT_EQ(transport_name(XPORT_RTU_UDP), "rtu-udp");
	ASSERT_EQ(transport_name(XPORT_MQTT), "mqtt");
	for (u32 i = 0; i <= XPORT_MQTT; i++)
		ASSERT_MSG(transport_name((transport_t)i)[0] != '\0', "mode %u has no name", i);
	ASSERT_EQ(transport_name((transport_t)(XPORT_MQTT + 1)), "");
}
