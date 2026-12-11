/* Endpoint faults (elk_set_fault on an endpoint): faults of the endpoint, applied by the media to the
 * bytes of a reply, whatever the protocol or the device. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "modbus/pdu.h"
#include "net/net_link.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "tests/tests_utils/test_support.h"
#include <stdio.h>
#include <string.h>
#ifndef _WIN32
#include <sys/socket.h>
#include <unistd.h>
#endif

static const u8 READ_REQ[] = { FC_READ_HOLDING_REGISTERS, 0x00, 0x00, 0x00, 0x01 };

enum
{
	TCP_REPLY_LEN = 11,	/**< MBAP header and a 4 byte PDU */
	RTU_REPLY_LEN = 7,	/**< unit, 4 byte PDU, CRC */
};

static void
setup(elk_t** ctx)
{
	elk_device_id_t	dev = ELK_DEVICE_NONE;
	elk_point_t	p   = { .id.modbus.space = ELK_HOLDING, .id.modbus.address = 0, .type = ELK_TYPE_U16, .value = 0x1234, .readable = true };

	ASSERT_EQ(elk_create(ctx), ELK_OK);
	ASSERT_EQ(elk_add_device(*ctx, &(elk_protocol_ids_t){ .modbus = { .address = 3 } }, "link", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_point(*ctx, dev, &p), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(*ctx, dev, "ep"), ELK_OK);
}

/* Serves the endpoint for @p ms. */
/* Always one step, even past the deadline: a slow host must still see the reopen that is due. */
static void
pump_until(elk_endpoint_t* endpoint, u64 deadline)
{
	do
		(void)elk_endpoint_step(endpoint, 1);
	while (os_now_ms() < deadline);
}

static void
pump(elk_endpoint_t* endpoint, u32 ms)
{
	pump_until(endpoint, os_now_ms() + ms);
}

static elk_fault_t
fault(elk_fault_kind_t kind, u32 percent)
{
	elk_fault_t f = elk_fault_defaults(kind);

	f.percent = percent;
	return f;
}

static elk_fault_t
restart_fault(u32 percent, u32 delay_ms)
{
	elk_fault_t f = fault(ELK_FAULT_RESTART, percent);

	f.delay_ms = delay_ms;
	return f;
}

/* Writes holding register 0 as the host: device state a restart of the endpoint must not touch. */
static void
host_write(elk_t* ctx, u16 value)
{
	ASSERT_EQ(elk_device_write(ctx, elk_device_at(ctx, 0), ELK_HOLDING, 0, 1, &value), ELK_OK);
}

static elk_endpoint_t*
make_server(elk_t* ctx, elk_transport_t mode, const char* id, u16* port)
{
	elk_endpoint_options_t	o      = elk_endpoint_options_defaults();
	elk_endpoint_t*		endpoint = NULL;

	o.id   = id;
	o.transport = mode;
	o.port = ts_free_port();
	*port  = o.port;
	if (elk_endpoint_create(ctx, &o, &endpoint) != ELK_OK)
		return NULL;
	return endpoint;
}

/* One MBAP request (transaction 1) over TCP and the raw reply; false when none came. */
static bool
tcp_ask(elk_endpoint_t* endpoint, int fd, u8 reply[TCP_REPLY_LEN], u32 pump_ms)
{
	if (!ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)))
		return false;
	pump(endpoint, pump_ms);
	return ts_recv_exact(fd, reply, TCP_REPLY_LEN, 100);
}

static u32
differing(const u8* a, const u8* b, u32 len)
{
	u32 n = 0;

	for (u32 i = 0; i < len; i++)
		n += a[i] != b[i];
	return n;
}

static u64
counter(const elk_endpoint_t* endpoint, const char* kind)
{
	char		text[32768];
	char		key[64];
	const char*	at;

	ASSERT(elk_endpoint_metrics(endpoint, text, sizeof(text)) > 0);
	snprintf(key, sizeof(key), "elk_endpoint_faults_total{kind=\"%s\"} ", kind);
	at = strstr(text, key);
	ASSERT(at != NULL);
	return strtoull(at + strlen(key), NULL, 10);
}

TEST(LinkDropOnTcpKeepsTheConnection)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = fault(ELK_FAULT_DROP, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(counter(endpoint, "drop"), 0);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DROP, &f), ELK_OK);
	ASSERT(!tcp_ask(endpoint, fd, reply, 100));
	ASSERT(ts_no_data(fd, 50));
	ASSERT_EQ(counter(endpoint, "drop"), 1);
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_DROP), ELK_OK);
	ASSERT(tcp_ask(endpoint, fd, reply, 100));	/* same connection, answered */
	ASSERT_EQ(reply[8], 2);
	ASSERT_EQ(counter(endpoint, "drop"), 1);
}

TEST(LinkDelayOnTcpHoldsTheReply)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = fault(ELK_FAULT_DELAY, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	f.delay_ms = 300;
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DELAY, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 150);
	ASSERT(ts_no_data(fd, 1));	/* not before the delay */
	pump(endpoint, 400);
	ASSERT(ts_recv_exact(fd, reply, sizeof(reply), 100));
	ASSERT_EQ(reply[9], 0x12);
	ASSERT_EQ(counter(endpoint, "delay"), 1);
}

TEST(LinkDelayAddsToTheDeviceDelay)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	link  = fault(ELK_FAULT_DELAY, 100);
	elk_fault_t	dev_f = fault(ELK_FAULT_DELAY, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	link.delay_ms  = 200;
	dev_f.delay_ms = 200;
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DELAY, &link), ELK_OK);
	ASSERT_EQ(elk_device_set_fault(ctx, elk_device_at(ctx, 0), ELK_FAULT_DELAY, &dev_f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 350);
	ASSERT(ts_no_data(fd, 1));	/* 200 + 200 ms in all */
	pump(endpoint, 500);
	ASSERT(ts_recv_exact(fd, reply, sizeof(reply), 100));
}

TEST(LinkDisconnectClosesTheTcpConnection)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = fault(ELK_FAULT_DISCONNECT, 100);
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DISCONNECT, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 100);
	ASSERT(ts_wait_eof(fd, 500));
	ASSERT_EQ(counter(endpoint, "disconnect"), 1);
}

static void
on_connection(void* user, elk_endpoint_t* endpoint, const elk_connection_t* event)
{
	(void)endpoint;
	if (!event->connected)
		*(elk_close_reason_t*)user = event->reason;
}

TEST(LinkDisconnectReportsTheDisconnectFaultReason)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint;
	elk_fault_t		f = fault(ELK_FAULT_DISCONNECT, 100);
	elk_close_reason_t	reason = ELK_CLOSE_NONE;
	u16			port;
	int			fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	ASSERT_EQ(elk_endpoint_set_connection_hook(endpoint, on_connection, &reason), ELK_OK);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DISCONNECT, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 100);
	ASSERT_EQ(reason, ELK_CLOSE_DISCONNECT_FAULT);
}

TEST(LinkCorruptOnTcpFlipsOneByte)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = fault(ELK_FAULT_CORRUPT, 100);
	u8		clean[TCP_REPLY_LEN];
	u8		bad[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(tcp_ask(endpoint, fd, clean, 50));
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_CORRUPT, &f), ELK_OK);
	ASSERT(tcp_ask(endpoint, fd, bad, 50));
	ASSERT_EQ(differing(clean, bad, TCP_REPLY_LEN), 1);
	ASSERT_EQ(counter(endpoint, "corrupt"), 1);
}

TEST(LinkCorruptOnRtuTcpFlipsOneByte)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = fault(ELK_FAULT_CORRUPT, 100);
	u8		clean[RTU_REPLY_LEN];
	u8		bad[RTU_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_RTU_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(ts_rtu_send(fd, 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 100);
	ASSERT(ts_recv_exact(fd, clean, sizeof(clean), 100));
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_CORRUPT, &f), ELK_OK);
	ASSERT(ts_rtu_send(fd, 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 100);
	ASSERT(ts_recv_exact(fd, bad, sizeof(bad), 100));
	ASSERT_EQ(differing(clean, bad, sizeof(clean)), 1);
}

TEST(LinkDropAndCorruptOnUdp)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	drop    = fault(ELK_FAULT_DROP, 100);
	elk_fault_t	corrupt = fault(ELK_FAULT_CORRUPT, 100);
	u8		clean[64];
	u8		bad[64];
	u16		port;
	int		fd;
	s32		n;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_UDP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_udp_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	ASSERT_EQ(ts_udp_recv(fd, clean, sizeof(clean), 100), TCP_REPLY_LEN);

	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DROP, &drop), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	ASSERT_EQ(ts_udp_recv(fd, bad, sizeof(bad), 50), -1);
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_DROP), ELK_OK);

	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_CORRUPT, &corrupt), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	n = ts_udp_recv(fd, bad, sizeof(bad), 100);
	ASSERT_EQ(n, TCP_REPLY_LEN);
	ASSERT_EQ(differing(clean, bad, TCP_REPLY_LEN), 1);
	ASSERT_EQ(counter(endpoint, "drop"), 1);
	ASSERT_EQ(counter(endpoint, "corrupt"), 1);
}

TEST(LinkDelayOnUdpHoldsTheReply)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = fault(ELK_FAULT_DELAY, 100);
	u8		reply[64];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_UDP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_udp_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	f.delay_ms = 300;
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DELAY, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 150);
	ASSERT(ts_no_data(fd, 1));
	pump(endpoint, 400);
	ASSERT_EQ(ts_udp_recv(fd, reply, sizeof(reply), 100), TCP_REPLY_LEN);
}

#ifndef _WIN32
TEST(LinkDropOnTheSerialLine)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint = NULL;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	elk_fault_t		f = fault(ELK_FAULT_DROP, 100);
	u8			reply[RTU_REPLY_LEN];
	int			pair[2];

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	DEFER(ts_defer_close_fd, &pair[0]);
	DEFER(ts_defer_close_fd, &pair[1]);
	o.id           = "ep";
	o.transport         = ELK_TRANSPORT_RTU_FD;
	o.fd           = pair[1];
	o.frame_gap_ms = 2;
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	DEFER(ts_defer_endpoint_close, &endpoint);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DROP, &f), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 100);
	ASSERT(ts_no_data(pair[0], 50));
	ASSERT_EQ(counter(endpoint, "drop"), 1);
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_DROP), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 100);
	ASSERT(ts_recv_exact(pair[0], reply, sizeof(reply), 100));
	ASSERT_EQ(reply[0], 3);
}

TEST(LinkCorruptAndDelayOnTheSerialLine)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint = NULL;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	elk_fault_t		corrupt = fault(ELK_FAULT_CORRUPT, 100);
	elk_fault_t		delay   = fault(ELK_FAULT_DELAY, 100);
	u8			clean[RTU_REPLY_LEN];
	u8			bad[RTU_REPLY_LEN];
	int			pair[2];

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	DEFER(ts_defer_close_fd, &pair[0]);
	DEFER(ts_defer_close_fd, &pair[1]);
	o.id           = "ep";
	o.transport         = ELK_TRANSPORT_RTU_FD;
	o.fd           = pair[1];
	o.frame_gap_ms = 2;
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	DEFER(ts_defer_endpoint_close, &endpoint);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 100);
	ASSERT(ts_recv_exact(pair[0], clean, sizeof(clean), 100));

	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_CORRUPT, &corrupt), ELK_OK);
	delay.delay_ms = 250;
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DELAY, &delay), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 120);
	ASSERT(ts_no_data(pair[0], 1));
	pump(endpoint, 400);
	ASSERT(ts_recv_exact(pair[0], bad, sizeof(bad), 100));
	ASSERT_EQ(differing(clean, bad, sizeof(clean)), 1);
}
TEST(LinkRestartOnTheSerialLineGoesSilentThenAnswersAgain)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint = NULL;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	elk_fault_t		f = restart_fault(100, 300);
	u8			reply[RTU_REPLY_LEN];
	int			pair[2];
	u64			down_at;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	DEFER(ts_defer_close_fd, &pair[0]);
	DEFER(ts_defer_close_fd, &pair[1]);
	o.id           = "ep";
	o.transport         = ELK_TRANSPORT_RTU_FD;
	o.fd           = pair[1];
	o.frame_gap_ms = 2;
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	DEFER(ts_defer_endpoint_close, &endpoint);
	host_write(ctx, 0x4321);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 50);
	down_at = os_now_ms();
	ASSERT(ts_no_data(pair[0], 30));
	ASSERT_EQ(counter(endpoint, "restart"), 1);
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_RESTART), ELK_OK);

	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));	/* sent while down: lost */
	pump(endpoint, 60);
	ASSERT(ts_no_data(pair[0], 30));

	pump_until(endpoint, down_at + 420);	/* line up again; nothing stale is answered */
	ASSERT(ts_no_data(pair[0], 30));
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(endpoint, 100);
	ASSERT(ts_recv_exact(pair[0], reply, sizeof(reply), 100));
	ASSERT_EQ(reply[0], 3);
	ASSERT_EQ(reply[3], 0x43);
}
#endif

TEST(LinkScheduleFiresOnExactlyTheFirstReplies)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = elk_fault_defaults(ELK_FAULT_DROP);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	f.percent           = 0;
	f.schedule_count    = 1;
	f.schedule[0].count = 2;
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DROP, &f), ELK_OK);
	ASSERT(!tcp_ask(endpoint, fd, reply, 60));
	ASSERT(!tcp_ask(endpoint, fd, reply, 60));
	ASSERT(tcp_ask(endpoint, fd, reply, 60));
	ASSERT(tcp_ask(endpoint, fd, reply, 60));
	ASSERT_EQ(counter(endpoint, "drop"), 2);
}

TEST(LinkRestartClosesTheConnectionsAndRefusesNewOnesWhileDown)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint;
	elk_fault_t		f = restart_fault(100, 300);
	elk_close_reason_t	reason = ELK_CLOSE_NONE;
	u8			reply[TCP_REPLY_LEN];
	u16			port;
	int			fd;
	int			late;
	u64			down_at;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	ASSERT_EQ(elk_endpoint_set_connection_hook(endpoint, on_connection, &reason), ELK_OK);
	host_write(ctx, 0x4321);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	down_at = os_now_ms();
	ASSERT(ts_wait_eof(fd, 500));	/* the reply was not written: the connection just ends */
	ASSERT_EQ(reason, ELK_CLOSE_RESTART_FAULT);
	ASSERT_EQ(counter(endpoint, "restart"), 1);

	late = ts_connect_loopback(port, AF_INET, 200);	/* the listener is closed */
	DEFER(ts_defer_close_fd, &late);
	ASSERT(late < 0);
	late = -1;

	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_RESTART), ELK_OK);
	pump_until(endpoint, down_at + 400);	/* past the down time */
	late = ts_connect_loopback(port, AF_INET, 1000);
	ASSERT(late >= 0);
	ASSERT(tcp_ask(endpoint, late, reply, 50));
	ASSERT_EQ(reply[9], 0x43);	/* the device kept what was written before the restart */
	ASSERT_EQ(reply[10], 0x21);
	ASSERT_EQ(counter(endpoint, "restart"), 1);
}

/* An endpoint created with port 0 comes back on the port the OS gave it, not on a new one. */
static void
restart_keeps_the_port(elk_transport_t mode)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint = NULL;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	elk_endpoint_options_t	got;
	elk_fault_t		f = restart_fault(100, 200);
	u8			reply[64];
	int			fd;
	u64			down_at;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	o.id   = "ep";
	o.transport = mode;
	o.port = 0;
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	DEFER(ts_defer_endpoint_close, &endpoint);
	ASSERT_EQ(elk_endpoint_options(endpoint, &got), ELK_OK);
	ASSERT(got.port != 0);
	fd = mode == ELK_TRANSPORT_UDP ? ts_udp_loopback(got.port, AF_INET, 1000) :
				    ts_connect_loopback(got.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	down_at = os_now_ms();
	ASSERT_EQ(counter(endpoint, "restart"), 1);
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_RESTART), ELK_OK);
	pump_until(endpoint, down_at + 300);	/* past the down time */
	ts_defer_close_fd(&fd);
	if (mode == ELK_TRANSPORT_UDP)
	{
		fd = ts_udp_loopback(got.port, AF_INET, 1000);
		ASSERT(fd >= 0);
		ASSERT(ts_mbap_send(fd, 3, 2, READ_REQ, sizeof(READ_REQ)));
		pump(endpoint, 50);
		ASSERT_EQ(ts_udp_recv(fd, reply, sizeof(reply), 100), TCP_REPLY_LEN);
	}
	else
	{
		fd = ts_connect_loopback(got.port, AF_INET, 1000);	/* the same port */
		ASSERT(fd >= 0);
		ASSERT(tcp_ask(endpoint, fd, reply, 50));
	}
	ASSERT_EQ(reply[9], 0x12);
	ASSERT_EQ(elk_endpoint_options(endpoint, &got), ELK_OK);
	ASSERT(got.port != 0);
}

TEST(LinkRestartOfAPortZeroTcpEndpointComesBackOnTheSamePort)
{
	restart_keeps_the_port(ELK_TRANSPORT_TCP);
}

TEST(LinkRestartOfAPortZeroUdpEndpointComesBackOnTheSamePort)
{
	restart_keeps_the_port(ELK_TRANSPORT_UDP);
}

TEST(LinkRestartWithoutDownTimeReopensAtTheNextStep)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = restart_fault(100, 0);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;
	int		again;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	ASSERT(ts_wait_eof(fd, 500));
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_RESTART), ELK_OK);
	again = ts_connect_loopback(port, AF_INET, 1000);	/* the listener is back */
	DEFER(ts_defer_close_fd, &again);
	ASSERT(again >= 0);
	ASSERT(tcp_ask(endpoint, again, reply, 50));
	ASSERT_EQ(reply[9], 0x12);
}

TEST(LinkRestartByScheduleFiresOnceAndEveryConnectionGoes)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = restart_fault(0, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		a;
	int		b;
	int		c;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	a = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &a);
	b = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &b);
	c = -1;
	DEFER(ts_defer_close_fd, &c);
	ASSERT(a >= 0 && b >= 0);
	f.schedule_count    = 1;
	f.schedule[0].count = 1;
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	pump(endpoint, 20);
	ASSERT(ts_mbap_send(a, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	ASSERT(ts_wait_eof(a, 500));
	ASSERT(ts_wait_eof(b, 500));	/* the other client goes too */
	pump(endpoint, 200);
	c = ts_connect_loopback(port, AF_INET, 1000);
	ASSERT(c >= 0);
	ASSERT(tcp_ask(endpoint, c, reply, 50));	/* the schedule had one step: no second restart */
	ASSERT(tcp_ask(endpoint, c, reply, 50));
	ASSERT_EQ(counter(endpoint, "restart"), 1);
}

TEST(LinkRestartWinsOverTheOtherKinds)
{
	net_link_t		link = { 0 };
	net_link_fault_t	all = { .percent = 100, .delay_ms = 40 };
	net_link_verdict_t	verdict;

	net_link_seed(&link, 1);
	net_link_set(&link, NET_LINK_DROP, &all, 0);
	net_link_set(&link, NET_LINK_DISCONNECT, &all, 0);
	net_link_set(&link, NET_LINK_RESTART, &all, 0);
	verdict = net_link_decide(&link, 1000);
	ASSERT(verdict.restart && verdict.drop);
	ASSERT_EQ(link.fired[NET_LINK_RESTART], 1);
	ASSERT_EQ(link.fired[NET_LINK_DISCONNECT] + link.fired[NET_LINK_DROP], 0);
	ASSERT(link.restart.down);
	ASSERT_EQ(link.restart.reopen_at_ms, 1040);
	ASSERT(!net_link_reopen_due(&link, 1039));
	ASSERT(net_link_reopen_due(&link, 1040));
}

TEST(LinkRestartOnUdpClosesTheSocketAndBindsItAgain)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = restart_fault(100, 300);
	u8		reply[64];
	u16		port;
	int		fd;
	u64		down_at;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_UDP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_udp_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	host_write(ctx, 0x4321);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	down_at = os_now_ms();
	ASSERT_EQ(ts_udp_recv(fd, reply, sizeof(reply), 50), -1);	/* no reply, and the socket is gone */
	ASSERT_EQ(counter(endpoint, "restart"), 1);
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_RESTART), ELK_OK);
	(void)ts_mbap_send(fd, 3, 2, READ_REQ, sizeof(READ_REQ));	/* nobody listens */
	pump(endpoint, 40);
	ASSERT_EQ(ts_udp_recv(fd, reply, sizeof(reply), 20), -1);

	pump_until(endpoint, down_at + 400);	/* bound again */
	ASSERT(ts_mbap_send(fd, 3, 3, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	ASSERT_EQ(ts_udp_recv(fd, reply, sizeof(reply), 100), TCP_REPLY_LEN);
	ASSERT_EQ(reply[9], 0x43);
}

TEST(LinkRestartRetriesWhileThePortIsTaken)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	elk_fault_t	f = restart_fault(100, 400);
	u8		reply[TCP_REPLY_LEN];
	os_addr_t	addr;
	os_socket_t	thief;
	u16		port;
	int		fd;
	int		stuck;
	int		again;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	DEFER(ts_defer_endpoint_close, &endpoint);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_RESTART, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(endpoint, 50);
	ASSERT(ts_wait_eof(fd, 500));
	ASSERT_EQ(elk_clear_fault(ctx, endpoint, ELK_FAULT_RESTART), ELK_OK);
	/* While the endpoint is down another process takes its port. */
	ASSERT(os_addr_parse(&addr, "127.0.0.1", port));
	thief = os_tcp_listen(&addr, 4);
	ASSERT(thief != OS_SOCKET_INVALID);
	pump(endpoint, 450);	/* the reopen is due and fails */
	stuck = ts_connect_loopback(port, AF_INET, 1000);	/* the thief accepts it, nobody answers */
	DEFER(ts_defer_close_fd, &stuck);
	ASSERT(stuck >= 0);
	ASSERT(!tcp_ask(endpoint, stuck, reply, 60));
	os_socket_close(thief);
	pump(endpoint, 800);	/* a later step reopens it */
	again = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &again);
	ASSERT(again >= 0);
	ASSERT(tcp_ask(endpoint, again, reply, 60));
	ASSERT_EQ(reply[9], 0x12);
}

TEST(LinkRejectsWhatALinkCannotDo)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	tcp;
	elk_endpoint_t*	udp;
	elk_fault_t	f = fault(ELK_FAULT_DROP, 100);
	elk_fault_t	bad;
	elk_fault_t	got = { 0 };
	u16		port;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	ASSERT_EQ(elk_device_add_endpoint(ctx, elk_device_at(ctx, 0), "tcp"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ctx, elk_device_at(ctx, 0), "udp"), ELK_OK);
	tcp = make_server(ctx, ELK_TRANSPORT_TCP, "tcp", &port);
	udp = make_server(ctx, ELK_TRANSPORT_UDP, "udp", &port);
	ASSERT(tcp != NULL && udp != NULL);

	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_ERROR, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_RESTART, &f), ELK_OK);	/* the restart of an endpoint */
	ASSERT(elk_endpoint_fault(tcp, ELK_FAULT_RESTART, &got));
	ASSERT_EQ(got.percent, 100);
	ASSERT_EQ(got.mode, ELK_CORRUPT_PDU);
	ASSERT_EQ(got.code, 0);
	ASSERT(!elk_endpoint_fault(tcp, ELK_FAULT_DROP, &got));
	ASSERT(!elk_endpoint_fault(tcp, ELK_FAULT_ERROR, &got));
	ASSERT(!elk_endpoint_fault(NULL, ELK_FAULT_RESTART, &got));
	ASSERT_EQ(elk_set_fault(ctx, udp, ELK_FAULT_RESTART, &f), ELK_OK);	/* in every mode */
	ASSERT_EQ(elk_clear_fault(ctx, tcp, ELK_FAULT_RESTART), ELK_OK);
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_SENSOR_DISCONNECT, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_KIND_COUNT, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DROP, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_endpoint_set_fault(NULL, ELK_FAULT_DROP, &f), ELK_ERR_INVALID);

	f = fault(ELK_FAULT_DISCONNECT, 100);
	ASSERT_EQ(elk_set_fault(ctx, udp, ELK_FAULT_DISCONNECT, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DISCONNECT, &f), ELK_OK);

	bad = fault(ELK_FAULT_CORRUPT, 100);
	bad.mode = ELK_CORRUPT_CHECKSUM;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_CORRUPT, &bad), ELK_ERR_INVALID);
	bad.mode = ELK_CORRUPT_REGISTER;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_CORRUPT, &bad), ELK_ERR_INVALID);

	bad = fault(ELK_FAULT_DELAY, 100);	/* delay_ms required */
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DELAY, &bad), ELK_ERR_INVALID);
	bad.delay_ms = 60001;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DELAY, &bad), ELK_ERR_INVALID);
	bad = fault(ELK_FAULT_DROP, 101);
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);
	bad = fault(ELK_FAULT_DROP, 100);
	bad.delay_ms = 5;	/* an option of another kind */
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);
	bad = fault(ELK_FAULT_DROP, 100);
	bad.schedule_count    = 1;	/* a percent with a schedule */
	bad.schedule[0].count = 1;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);

	ASSERT_EQ(elk_clear_fault(ctx, tcp, ELK_FAULT_DROP), ELK_ERR_INVALID);	/* not set */
	ASSERT_EQ(elk_clear_fault(ctx, tcp, ELK_FAULT_DISCONNECT), ELK_OK);
	ASSERT_EQ(elk_clear_fault(ctx, tcp, ELK_FAULT_DISCONNECT), ELK_ERR_INVALID);
	ASSERT_EQ(elk_clear_fault(ctx, tcp, ELK_FAULT_ERROR), ELK_ERR_INVALID);
	ASSERT_EQ(elk_endpoint_clear_fault(NULL, ELK_FAULT_DROP), ELK_ERR_INVALID);

	bad = fault(ELK_FAULT_RESTART, 100);	/* delay_ms is the down time: at most 60000 */
	bad.delay_ms = 60001;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_RESTART, &bad), ELK_ERR_INVALID);
	bad.delay_ms = 60000;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_RESTART, &bad), ELK_OK);
	bad = fault(ELK_FAULT_DROP, 100);
	bad.delay_ms = 5;
	ASSERT_EQ(elk_set_fault(ctx, tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_fault(ctx, elk_device_at(ctx, 0), ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);
}

TEST(LinkRestartOfADeviceHasNoDownTime)
{
	elk_t*		ctx = NULL;
	elk_fault_t	f = fault(ELK_FAULT_RESTART, 100);

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	ASSERT_EQ(elk_set_fault(ctx, elk_device_at(ctx, 0), ELK_FAULT_RESTART, &f), ELK_OK);
	f.delay_ms = 5;
	ASSERT_EQ(elk_set_fault(ctx, elk_device_at(ctx, 0), ELK_FAULT_RESTART, &f), ELK_ERR_INVALID);
}

TEST(LinkMetricsListEveryKind)
{
	elk_t*		ctx = NULL;
	elk_endpoint_t*	endpoint;
	char		text[32768];
	u16		port;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	endpoint = make_server(ctx, ELK_TRANSPORT_TCP, "ep", &port);
	ASSERT(endpoint != NULL);
	ASSERT(elk_endpoint_metrics(endpoint, text, sizeof(text)) > 0);
	ASSERT(strstr(text, "# TYPE elk_endpoint_faults_total counter") != NULL);
	ASSERT_EQ(counter(endpoint, "delay"), 0);
	ASSERT_EQ(counter(endpoint, "drop"), 0);
	ASSERT_EQ(counter(endpoint, "disconnect"), 0);
	ASSERT_EQ(counter(endpoint, "corrupt"), 0);
	ASSERT_EQ(counter(endpoint, "restart"), 0);
}

TEST(LinkRngIsApartFromTheDeviceFaultRolls)
{
	net_link_t	link = { 0 };
	net_link_t	idle = { 0 };
	net_link_fault_t	drop = { .percent = 50 };

	net_link_seed(&link, 7);
	idle = link;
	(void)net_link_decide(&link, 0);	/* nothing set: no roll, no change */
	ASSERT_EQ(memcmp(&link, &idle, sizeof(link)), 0);
	net_link_set(&link, NET_LINK_DROP, &drop, 0);
	(void)net_link_decide(&link, 0);
	ASSERT(memcmp(&link.rng, &idle.rng, sizeof(link.rng)) != 0);
}

/* Which of @p count requests a device drop of 50% (seed 7) leaves unanswered, as bits; with a
 * link delay of 1 ms on top when @p with_link. */
static u32
answered_pattern(bool with_link, u32 count)
{
	elk_t*			ctx = NULL;
	elk_endpoint_t*		endpoint;
	elk_endpoint_options_t	o = elk_endpoint_options_defaults();
	elk_fault_t		device_drop = fault(ELK_FAULT_DROP, 50);
	elk_fault_t		link        = fault(ELK_FAULT_DELAY, 100);
	u8			reply[64];
	u32			pattern = 0;
	int			fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	o.id   = "ep";
	o.transport = ELK_TRANSPORT_UDP;
	o.port = ts_free_port();
	o.seed = 7;
	ASSERT_EQ(elk_endpoint_create(ctx, &o, &endpoint), ELK_OK);
	DEFER(ts_defer_endpoint_close, &endpoint);
	ASSERT_EQ(elk_device_set_fault(ctx, elk_device_at(ctx, 0), ELK_FAULT_DROP, &device_drop), ELK_OK);
	link.delay_ms = 1;
	if (with_link)
		ASSERT_EQ(elk_set_fault(ctx, endpoint, ELK_FAULT_DELAY, &link), ELK_OK);
	fd = ts_udp_loopback(o.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	for (u32 i = 0; i < count; i++)
	{
		ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
		pump(endpoint, 15);
		if (ts_udp_recv(fd, reply, sizeof(reply), 20) > 0)
			pattern |= 1u << i;
	}
	return pattern;
}

TEST(LinkFaultsDoNotChangeTheDeviceFaultRolls)
{
	u32 alone = answered_pattern(false, 24);

	ASSERT(alone != 0 && alone != (1u << 24) - 1);	/* a mix of answers and drops */
	ASSERT_EQ(answered_pattern(true, 24), alone);
}
