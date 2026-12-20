/* The `duplex` flag of net_proto_t: a stream medium reads a client while a reply is queued only when
 * the adapter says so. The adapter here has a reply queued all the time (an endless output) and
 * counts what it is fed. */
#define _GNU_SOURCE
#include "vtest.h"
#include "build_config.h"
#include "tests/tests_utils/test_case.h"
#include "tests/tests_utils/test_support.h"
#include "net/net_tcp_stream.h"
#include "os/os_socket.h"
#include "os/os_time.h"
#include "util/step.h"
#include <arpa/inet.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#if WITH_TLS
#include "tests/tests_utils/tls_client.h"
#endif

typedef struct
{
	_Atomic u32	fed;		/**< bytes the medium handed to feed() */
	u8		out[1024];
} endless_t;

typedef struct
{
	net_stream_t	stream;
	endless_t	adapter;
	u8		state[1];
	pthread_t	thread;
	_Atomic bool	stop;
	bool		running;
	net_tls_ctx_t	tls;
} fixture_t;

static void	endless_open(void* a, net_conn_t* c, u64 now) { (void)a; (void)c; (void)now; }
static void	endless_close(void* a, net_conn_t* c) { (void)a; (void)c; }
static u32	endless_room(void* a, net_conn_t* c) { (void)a; (void)c; return 64; }
static void	endless_eof(void* a, net_conn_t* c, u64 now) { (void)a; (void)c; (void)now; }
static u64	endless_deadline(void* a, net_conn_t* c, u64 now) { (void)a; (void)c; (void)now; return 0; }
static void	endless_tick(void* a, net_conn_t* c, u64 now, u64 us) { (void)a; (void)c; (void)now; (void)us; }
static bool	endless_busy(void* a, net_conn_t* c) { (void)a; (void)c; return false; }
static void	endless_sent(void* a, net_conn_t* c, u32 n) { (void)a; (void)c; (void)n; }
static bool	endless_close_requested(void* a, net_conn_t* c) { (void)a; (void)c; return false; }

static void
endless_feed(void* a, net_conn_t* c, const u8* data, u32 n, u64 now, u64 us)
{
	(void)c;
	(void)data;
	(void)now;
	(void)us;
	atomic_fetch_add(&((endless_t*)a)->fed, n);
}

/* Always one reply queued: sending it never finishes. */
static bool
endless_reply(void* a, net_conn_t* c, net_reply_t* out)
{
	(void)c;
	*out = (net_reply_t){ .buf = ((endless_t*)a)->out, .len = sizeof(((endless_t*)a)->out) };
	return true;
}

#define ENDLESS_PROTO(var, duplex_value)					\
	static const net_proto_t var = {					\
		.name = #var, .duplex = (duplex_value),			\
		.open = endless_open, .close = endless_close, .rx_room = endless_room,	\
		.feed = endless_feed, .eof = endless_eof, .deadline = endless_deadline,	\
		.tick = endless_tick, .busy = endless_busy, .reply = endless_reply,	\
		.reply_sent = endless_sent, .close_requested = endless_close_requested }

ENDLESS_PROTO(duplex_proto, true);
ENDLESS_PROTO(simplex_proto, false);

static void*
fixture_main(void* arg)
{
	fixture_t*	f = arg;

	while (!atomic_load(&f->stop))
		net_stream_step(&f->stream, 10);
	return NULL;
}

static void
fixture_stop(void* arg)
{
	fixture_t*	f = arg;

	if (!f->running)
		return;
	atomic_store(&f->stop, true);
	pthread_join(f->thread, NULL);
	net_stream_close(&f->stream);
	net_tls_ctx_close(&f->tls);
	f->running = false;
}

static bool
fixture_start(fixture_t* f, const net_proto_t* proto, bool tls)
{
	memset(f, 0, sizeof(*f));
	net_stream_init(&f->stream, proto, &f->adapter, f->state, 1, sizeof(f->state[0]), 0, NULL);
	if (tls)
	{
		net_tls_config_t	config = { .certificate = "tests/tls/server.pem", .private_key = "tests/tls/server.key" };

		if (!net_tls_ctx_init(&f->tls, &config))
			return false;
		net_stream_set_tls(&f->stream, &f->tls, 2000);
	}
	if (net_stream_listen(&f->stream, "127.0.0.1", 0) < 0)
		return false;
	f->running = pthread_create(&f->thread, NULL, fixture_main, f) == 0;
	return f->running;
}

static u16
fixture_port(const fixture_t* f)
{
	return os_socket_port(f->stream.pool.listen_fd);
}

static void
close_fd(void* arg)
{
	int*	fd = arg;

	if (*fd >= 0)
		close(*fd);
	*fd = -1;
}

/* Sends five bytes, reads the endless output meanwhile and gives the medium @p ms to feed them. */
static u32
fed_after(fixture_t* f, int fd, u32 ms)
{
	static const u8	hello[] = "hello";
	u8		sink[512];
	u64		end = os_now_ms() + ms;

	ASSERT(ts_send_socket(fd, hello, 5));
	ts_set_recv_timeout(fd, 20);
	while (os_now_ms() < end &&
	       atomic_load(&f->adapter.fed) < 5)
		(void)recv(fd, sink, sizeof(sink), 0);
	return atomic_load(&f->adapter.fed);
}

TEST(NetStreamReadsAClientWhileAReplyIsQueuedWhenTheAdapterIsDuplex)
{
	fixture_t	f;
	int		fd = -1;

	DEFER(fixture_stop, &f);
	DEFER(close_fd, &fd);
	ASSERT(fixture_start(&f, &duplex_proto, false));
	fd = ts_connect_loopback(fixture_port(&f), AF_INET, 2000);
	ASSERT(fd >= 0);
	ASSERT_EQ(fed_after(&f, fd, 3000), 5);
}

TEST(NetStreamStillReadsNothingWhileAReplyIsQueuedByDefault)
{
	fixture_t	f;
	int		fd = -1;

	DEFER(fixture_stop, &f);
	DEFER(close_fd, &fd);
	ASSERT(fixture_start(&f, &simplex_proto, false));
	fd = ts_connect_loopback(fixture_port(&f), AF_INET, 2000);
	ASSERT(fd >= 0);
	ASSERT_EQ(fed_after(&f, fd, 400), 0);
}

#if WITH_TLS
TEST(NetStreamReadsATlsClientWhileAReplyIsQueuedWhenTheAdapterIsDuplex)
{
	fixture_t	f;
	tls_client_t	client = { .fd = -1, .ssl = NULL };
	u8		sink[256];
	u64		end;

	DEFER(fixture_stop, &f);
	ASSERT(fixture_start(&f, &duplex_proto, true));
	ASSERT_MSG(tls_client_open(fixture_port(&f), NULL, NULL, "tests/tls/ca.pem", &client), "TLS client: %s",
		   tls_client_error());
	ASSERT(tls_client_write_all(&client, (const u8*)"hello", 5));
	end = os_now_ms() + 3000;
	while (os_now_ms() < end &&
	       atomic_load(&f.adapter.fed) < 5)
		ASSERT(tls_client_read_exact(&client, sink, sizeof(sink)));
	ASSERT_EQ(atomic_load(&f.adapter.fed), 5);
	tls_client_close(&client);
}
#endif
