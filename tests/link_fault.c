/* Link faults (elk_server_set_link_fault): faults of the endpoint, applied by the media to the
 * bytes of a reply, whatever the protocol or the device. */
#define _GNU_SOURCE
#include "vtest.h"
#include "tests/tests_utils/test_case.h"
#include "elk.h"
#include "modbus/pdu.h"
#include "net/net_link.h"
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
	elk_device_t*	dev = NULL;
	elk_point_t	p   = { .space = ELK_HOLDING, .address = 0, .type = ELK_TYPE_U16, .value = 0x1234 };

	ASSERT_EQ(elk_create(ctx), ELK_OK);
	ASSERT_EQ(elk_add_device(*ctx, 3, "link", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_point(dev, &p), ELK_OK);
}

/* Serves the server for @p ms. */
static void
pump(elk_server_t* server, u32 ms)
{
	for (u64 deadline = os_now_ms() + ms; os_now_ms() < deadline;)
		(void)elk_server_step(server, 1);
}

static elk_fault_t
fault(elk_fault_kind_t kind, u32 percent)
{
	elk_fault_t f = elk_fault_defaults(kind);

	f.percent = percent;
	return f;
}

static elk_server_t*
make_server(elk_t* ctx, elk_mode_t mode, u16* port)
{
	elk_server_options_t	o      = elk_server_options_defaults();
	elk_server_t*		server = NULL;

	o.mode = mode;
	o.port = ts_free_port();
	*port  = o.port;
	if (elk_server_create(ctx, &o, &server) != ELK_OK)
		return NULL;
	return server;
}

/* One MBAP request (transaction 1) over TCP and the raw reply; false when none came. */
static bool
tcp_ask(elk_server_t* server, int fd, u8 reply[TCP_REPLY_LEN], u32 pump_ms)
{
	if (!ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)))
		return false;
	pump(server, pump_ms);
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
counter(const elk_server_t* server, const char* kind)
{
	char		text[32768];
	char		key[64];
	const char*	at;

	ASSERT(elk_server_metrics(server, text, sizeof(text)) > 0);
	snprintf(key, sizeof(key), "elk_link_faults_total{kind=\"%s\"} ", kind);
	at = strstr(text, key);
	ASSERT(at != NULL);
	return strtoull(at + strlen(key), NULL, 10);
}

TEST(LinkDropOnTcpKeepsTheConnection)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = fault(ELK_FAULT_DROP, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT_EQ(counter(server, "drop"), 0);
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DROP, &f), ELK_OK);
	ASSERT(!tcp_ask(server, fd, reply, 100));
	ASSERT(ts_no_data(fd, 50));
	ASSERT_EQ(counter(server, "drop"), 1);
	ASSERT_EQ(elk_server_clear_link_fault(server, ELK_FAULT_DROP), ELK_OK);
	ASSERT(tcp_ask(server, fd, reply, 100));	/* same connection, answered */
	ASSERT_EQ(reply[8], 2);
	ASSERT_EQ(counter(server, "drop"), 1);
}

TEST(LinkDelayOnTcpHoldsTheReply)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = fault(ELK_FAULT_DELAY, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	f.delay_ms = 300;
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DELAY, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 150);
	ASSERT(ts_no_data(fd, 1));	/* not before the delay */
	pump(server, 400);
	ASSERT(ts_recv_exact(fd, reply, sizeof(reply), 100));
	ASSERT_EQ(reply[9], 0x12);
	ASSERT_EQ(counter(server, "delay"), 1);
}

TEST(LinkDelayAddsToTheDeviceDelay)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	link  = fault(ELK_FAULT_DELAY, 100);
	elk_fault_t	dev_f = fault(ELK_FAULT_DELAY, 100);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	link.delay_ms  = 200;
	dev_f.delay_ms = 200;
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DELAY, &link), ELK_OK);
	ASSERT_EQ(elk_device_set_fault(elk_device_at(ctx, 0), ELK_FAULT_DELAY, &dev_f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 350);
	ASSERT(ts_no_data(fd, 1));	/* 200 + 200 ms in all */
	pump(server, 500);
	ASSERT(ts_recv_exact(fd, reply, sizeof(reply), 100));
}

TEST(LinkDisconnectClosesTheTcpConnection)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = fault(ELK_FAULT_DISCONNECT, 100);
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DISCONNECT, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 100);
	ASSERT(ts_wait_eof(fd, 500));
	ASSERT_EQ(counter(server, "disconnect"), 1);
}

static void
on_connection(void* user, elk_server_t* server, const elk_connection_t* event)
{
	(void)server;
	if (!event->connected)
		*(elk_close_reason_t*)user = event->reason;
}

TEST(LinkDisconnectReportsTheDisconnectFaultReason)
{
	elk_t*			ctx = NULL;
	elk_server_t*		server;
	elk_fault_t		f = fault(ELK_FAULT_DISCONNECT, 100);
	elk_close_reason_t	reason = ELK_CLOSE_NONE;
	u16			port;
	int			fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	ASSERT_EQ(elk_server_set_connection_hook(server, on_connection, &reason), ELK_OK);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DISCONNECT, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 100);
	ASSERT_EQ(reason, ELK_CLOSE_DISCONNECT_FAULT);
}

TEST(LinkCorruptOnTcpFlipsOneByte)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = fault(ELK_FAULT_CORRUPT, 100);
	u8		clean[TCP_REPLY_LEN];
	u8		bad[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(tcp_ask(server, fd, clean, 50));
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_CORRUPT, &f), ELK_OK);
	ASSERT(tcp_ask(server, fd, bad, 50));
	ASSERT_EQ(differing(clean, bad, TCP_REPLY_LEN), 1);
	ASSERT_EQ(counter(server, "corrupt"), 1);
}

TEST(LinkCorruptOnRtuTcpFlipsOneByte)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = fault(ELK_FAULT_CORRUPT, 100);
	u8		clean[RTU_REPLY_LEN];
	u8		bad[RTU_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_RTU_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(ts_rtu_send(fd, 3, READ_REQ, sizeof(READ_REQ), true));
	pump(server, 100);
	ASSERT(ts_recv_exact(fd, clean, sizeof(clean), 100));
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_CORRUPT, &f), ELK_OK);
	ASSERT(ts_rtu_send(fd, 3, READ_REQ, sizeof(READ_REQ), true));
	pump(server, 100);
	ASSERT(ts_recv_exact(fd, bad, sizeof(bad), 100));
	ASSERT_EQ(differing(clean, bad, sizeof(clean)), 1);
}

TEST(LinkDropAndCorruptOnUdp)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	drop    = fault(ELK_FAULT_DROP, 100);
	elk_fault_t	corrupt = fault(ELK_FAULT_CORRUPT, 100);
	u8		clean[64];
	u8		bad[64];
	u16		port;
	int		fd;
	s32		n;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_UDP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_udp_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	ASSERT(fd >= 0);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 50);
	ASSERT_EQ(ts_udp_recv(fd, clean, sizeof(clean), 100), TCP_REPLY_LEN);

	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DROP, &drop), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 50);
	ASSERT_EQ(ts_udp_recv(fd, bad, sizeof(bad), 50), -1);
	ASSERT_EQ(elk_server_clear_link_fault(server, ELK_FAULT_DROP), ELK_OK);

	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_CORRUPT, &corrupt), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 50);
	n = ts_udp_recv(fd, bad, sizeof(bad), 100);
	ASSERT_EQ(n, TCP_REPLY_LEN);
	ASSERT_EQ(differing(clean, bad, TCP_REPLY_LEN), 1);
	ASSERT_EQ(counter(server, "drop"), 1);
	ASSERT_EQ(counter(server, "corrupt"), 1);
}

TEST(LinkDelayOnUdpHoldsTheReply)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = fault(ELK_FAULT_DELAY, 100);
	u8		reply[64];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_UDP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_udp_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	f.delay_ms = 300;
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DELAY, &f), ELK_OK);
	ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
	pump(server, 150);
	ASSERT(ts_no_data(fd, 1));
	pump(server, 400);
	ASSERT_EQ(ts_udp_recv(fd, reply, sizeof(reply), 100), TCP_REPLY_LEN);
}

#ifndef _WIN32
TEST(LinkDropOnTheSerialLine)
{
	elk_t*			ctx = NULL;
	elk_server_t*		server = NULL;
	elk_server_options_t	o = elk_server_options_defaults();
	elk_fault_t		f = fault(ELK_FAULT_DROP, 100);
	u8			reply[RTU_REPLY_LEN];
	int			pair[2];

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	ASSERT_EQ(socketpair(AF_UNIX, SOCK_STREAM, 0, pair), 0);
	DEFER(ts_defer_close_fd, &pair[0]);
	DEFER(ts_defer_close_fd, &pair[1]);
	o.mode         = ELK_MODE_RTU_FD;
	o.fd           = pair[1];
	o.frame_gap_ms = 2;
	ASSERT_EQ(elk_server_create(ctx, &o, &server), ELK_OK);
	DEFER(ts_defer_server_close, &server);
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DROP, &f), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(server, 100);
	ASSERT(ts_no_data(pair[0], 50));
	ASSERT_EQ(counter(server, "drop"), 1);
	ASSERT_EQ(elk_server_clear_link_fault(server, ELK_FAULT_DROP), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(server, 100);
	ASSERT(ts_recv_exact(pair[0], reply, sizeof(reply), 100));
	ASSERT_EQ(reply[0], 3);
}

TEST(LinkCorruptAndDelayOnTheSerialLine)
{
	elk_t*			ctx = NULL;
	elk_server_t*		server = NULL;
	elk_server_options_t	o = elk_server_options_defaults();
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
	o.mode         = ELK_MODE_RTU_FD;
	o.fd           = pair[1];
	o.frame_gap_ms = 2;
	ASSERT_EQ(elk_server_create(ctx, &o, &server), ELK_OK);
	DEFER(ts_defer_server_close, &server);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(server, 100);
	ASSERT(ts_recv_exact(pair[0], clean, sizeof(clean), 100));

	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_CORRUPT, &corrupt), ELK_OK);
	delay.delay_ms = 250;
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DELAY, &delay), ELK_OK);
	ASSERT(ts_rtu_send(pair[0], 3, READ_REQ, sizeof(READ_REQ), true));
	pump(server, 120);
	ASSERT(ts_no_data(pair[0], 1));
	pump(server, 400);
	ASSERT(ts_recv_exact(pair[0], bad, sizeof(bad), 100));
	ASSERT_EQ(differing(clean, bad, sizeof(clean)), 1);
}
#endif

TEST(LinkScheduleFiresOnExactlyTheFirstReplies)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	elk_fault_t	f = elk_fault_defaults(ELK_FAULT_DROP);
	u8		reply[TCP_REPLY_LEN];
	u16		port;
	int		fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	DEFER(ts_defer_server_close, &server);
	fd = ts_connect_loopback(port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	f.percent           = 0;
	f.schedule_count    = 1;
	f.schedule[0].count = 2;
	ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DROP, &f), ELK_OK);
	ASSERT(!tcp_ask(server, fd, reply, 60));
	ASSERT(!tcp_ask(server, fd, reply, 60));
	ASSERT(tcp_ask(server, fd, reply, 60));
	ASSERT(tcp_ask(server, fd, reply, 60));
	ASSERT_EQ(counter(server, "drop"), 2);
}

TEST(LinkRejectsWhatALinkCannotDo)
{
	elk_t*		ctx = NULL;
	elk_server_t*	tcp;
	elk_server_t*	udp;
	elk_fault_t	f = fault(ELK_FAULT_DROP, 100);
	elk_fault_t	bad;
	u16		port;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	tcp = make_server(ctx, ELK_MODE_TCP, &port);
	udp = make_server(ctx, ELK_MODE_UDP, &port);
	ASSERT(tcp != NULL && udp != NULL);

	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_EXCEPTION, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_RESTART, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_SENSOR_DISCONNECT, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_KIND_COUNT, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DROP, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_set_link_fault(NULL, ELK_FAULT_DROP, &f), ELK_ERR_INVALID);

	f = fault(ELK_FAULT_DISCONNECT, 100);
	ASSERT_EQ(elk_server_set_link_fault(udp, ELK_FAULT_DISCONNECT, &f), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DISCONNECT, &f), ELK_OK);

	bad = fault(ELK_FAULT_CORRUPT, 100);
	bad.mode = ELK_CORRUPT_CHECKSUM;
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_CORRUPT, &bad), ELK_ERR_INVALID);
	bad.mode = ELK_CORRUPT_REGISTER;
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_CORRUPT, &bad), ELK_ERR_INVALID);

	bad = fault(ELK_FAULT_DELAY, 100);	/* delay_ms required */
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DELAY, &bad), ELK_ERR_INVALID);
	bad.delay_ms = 60001;
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DELAY, &bad), ELK_ERR_INVALID);
	bad = fault(ELK_FAULT_DROP, 101);
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);
	bad = fault(ELK_FAULT_DROP, 100);
	bad.delay_ms = 5;	/* an option of another kind */
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);
	bad = fault(ELK_FAULT_DROP, 100);
	bad.schedule_count    = 1;	/* a percent with a schedule */
	bad.schedule[0].count = 1;
	ASSERT_EQ(elk_server_set_link_fault(tcp, ELK_FAULT_DROP, &bad), ELK_ERR_INVALID);

	ASSERT_EQ(elk_server_clear_link_fault(tcp, ELK_FAULT_DROP), ELK_ERR_INVALID);	/* not set */
	ASSERT_EQ(elk_server_clear_link_fault(tcp, ELK_FAULT_DISCONNECT), ELK_OK);
	ASSERT_EQ(elk_server_clear_link_fault(tcp, ELK_FAULT_DISCONNECT), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_clear_link_fault(tcp, ELK_FAULT_EXCEPTION), ELK_ERR_INVALID);
	ASSERT_EQ(elk_server_clear_link_fault(NULL, ELK_FAULT_DROP), ELK_ERR_INVALID);
}

TEST(LinkMetricsListEveryKind)
{
	elk_t*		ctx = NULL;
	elk_server_t*	server;
	char		text[32768];
	u16		port;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	server = make_server(ctx, ELK_MODE_TCP, &port);
	ASSERT(server != NULL);
	ASSERT(elk_server_metrics(server, text, sizeof(text)) > 0);
	ASSERT(strstr(text, "# TYPE elk_link_faults_total counter") != NULL);
	ASSERT_EQ(counter(server, "delay"), 0);
	ASSERT_EQ(counter(server, "drop"), 0);
	ASSERT_EQ(counter(server, "disconnect"), 0);
	ASSERT_EQ(counter(server, "corrupt"), 0);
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
	elk_server_t*		server;
	elk_server_options_t	o = elk_server_options_defaults();
	elk_fault_t		device_drop = fault(ELK_FAULT_DROP, 50);
	elk_fault_t		link        = fault(ELK_FAULT_DELAY, 100);
	u8			reply[64];
	u32			pattern = 0;
	int			fd;

	DEFER(ts_defer_destroy, &ctx);
	setup(&ctx);
	o.mode = ELK_MODE_UDP;
	o.port = ts_free_port();
	o.seed = 7;
	ASSERT_EQ(elk_server_create(ctx, &o, &server), ELK_OK);
	DEFER(ts_defer_server_close, &server);
	ASSERT_EQ(elk_device_set_fault(elk_device_at(ctx, 0), ELK_FAULT_DROP, &device_drop), ELK_OK);
	link.delay_ms = 1;
	if (with_link)
		ASSERT_EQ(elk_server_set_link_fault(server, ELK_FAULT_DELAY, &link), ELK_OK);
	fd = ts_udp_loopback(o.port, AF_INET, 1000);
	DEFER(ts_defer_close_fd, &fd);
	for (u32 i = 0; i < count; i++)
	{
		ASSERT(ts_mbap_send(fd, 3, 1, READ_REQ, sizeof(READ_REQ)));
		pump(server, 15);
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
