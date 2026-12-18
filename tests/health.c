/* elk_health(): the state of each endpoint and remote, so that one link going down shows while the
 * others stay up. */
#include "vtest.h"
#include "elk.h"
#include "util/health.h"
#include "tests/tests_utils/test_support.h"
#include "os/os_time.h"
#include "tests/tests_utils/tls_client.h"
#include <signal.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <unistd.h>

TS_CONTEXT_PER_TEST(ts_ctx)

static const char*
serve(elk_t* ctx, const char* id)
{
	elk_endpoint_t	so = { 0 };
	const char*		endpoint = NULL;

	so.name   = id;
	so.link.tcp.port = ts_free_port();
	if (ts_endpoint_create(ctx, &so, &endpoint) != ELK_OK)
		return NULL;
	return endpoint;
}

/* What the state hook saw, in order. */
typedef struct
{
	u32		count;
	elk_object_kind_t kind[8];
	char		name[8][32];
	elk_state_t	from[8];
	elk_state_t	to[8];
	u64		changes[8];
	char		detail[8][64];
} seen_t;

static void
on_state(void* user, const elk_state_change_t* c)
{
	seen_t*	seen = user;
	u32	i    = seen->count++;

	if (i >= 8)
		return;
	seen->kind[i]    = c->kind;
	seen->from[i]    = c->from;
	seen->to[i]      = c->to;
	seen->changes[i] = c->changes;
	snprintf(seen->name[i], sizeof(seen->name[i]), "%s", c->name);
	snprintf(seen->detail[i], sizeof(seen->detail[i]), "%s", c->detail);
}

TEST(StateHookReportsEachChangeOfAnEndpointOnce)
{
	seen_t		seen = { 0 };
	elk_health_t	h;
	const char*	e;

	ASSERT_EQ(elk_set_state_hook(NULL, on_state, &seen), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_state_hook(ts_ctx, on_state, &seen), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	e = serve(ts_ctx, "front");
	ASSERT_MSG(e != NULL, "%s", elk_last_error(ts_ctx));

	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(seen.kind[0], ELK_OBJECT_ENDPOINT);
	ASSERT_EQ(seen.name[0], "front");
	ASSERT_EQ(seen.from[0], ELK_STATE_STARTING);
	ASSERT_EQ(seen.to[0], ELK_STATE_UP);
	ASSERT_EQ(seen.changes[0], 1);
	ASSERT_EQ(seen.detail[0], "");

	/* Reading the state again, or stepping, adds nothing while it holds. */
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	(void)elk_step(ts_ctx, 0);
	ASSERT_EQ(seen.count, 1);

	(void)elk_stop_endpoint(ts_ctx, e);		/* only sets a flag, so it reports nothing itself */
	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(seen.count, 2);
	ASSERT_EQ(seen.from[1], ELK_STATE_UP);
	ASSERT_EQ(seen.to[1], ELK_STATE_STOPPED);
	ASSERT_EQ(seen.changes[1], 2);
	ASSERT_EQ(seen.detail[1], "stopped");

	/* A removed hook hears nothing; a hook installed later hears only what comes after. */
	ASSERT_EQ(elk_set_state_hook(ts_ctx, NULL, NULL), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "e", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "e", "back"), ELK_OK);
	ASSERT(serve(ts_ctx, "back") != NULL);
	ASSERT_EQ(seen.count, 2);
}

TEST(StateHookReportsARemoteGoingDown)
{
	seen_t			seen = { 0 };
	elk_client_options_t	o = { 0 };
	elk_health_t		h;

	o.link.tcp.port       = ts_free_port();		/* nothing listens there */
	o.timeout_ms = 500;
	ASSERT_EQ(elk_set_state_hook(ts_ctx, on_state, &seen), ELK_OK);
	ASSERT_EQ(elk_add_remote(ts_ctx, "gone", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);
	ASSERT_EQ(seen.count, 0);		/* starting is where it begins, not a change */

	ASSERT_EQ(ts_remote_write16(ts_ctx, "gone", 0, ELK_MODBUS_HOLDING, 3, 1), ELK_OK);
	for (u32 i = 0; i < 300 && seen.count == 0; i++)
		(void)elk_step(ts_ctx, 10);
	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(seen.kind[0], ELK_OBJECT_REMOTE);
	ASSERT_EQ(seen.name[0], "gone");
	ASSERT_EQ(seen.from[0], ELK_STATE_STARTING);
	ASSERT_EQ(seen.to[0], ELK_STATE_DOWN);
	ASSERT(seen.detail[0][0] != '\0');
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_OK);
	ASSERT_EQ(h.changes, seen.changes[0]);
}

TEST(HealthEndpointIsUpUntilItIsStopped)
{
	elk_health_t	h;
	const char*	named;
	const char*	second;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	named = serve(ts_ctx, "front");
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "e", .ids = { ELK_MODBUS_UNIT(2) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "e", "back"), ELK_OK);
	second = serve(ts_ctx, "back");
	ASSERT_MSG(named != NULL && second != NULL, "%s", elk_last_error(ts_ctx));

	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.kind, ELK_OBJECT_ENDPOINT);
	ASSERT_EQ(h.name, "front");
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.changes, 1);	/* STARTING to UP */
	ASSERT_EQ(h.detail, "");
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 1, &h), ELK_OK);
	ASSERT_EQ(h.name, "back");

	(void)elk_stop_endpoint(ts_ctx, named);
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_STOPPED);
	ASSERT_EQ(h.changes, 2);
	ASSERT_EQ(h.detail, "stopped");
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 1, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);	/* the other one is not touched */
	ASSERT_EQ(health_state_name(ELK_STATE_STOPPED), "stopped");
}

TEST(HealthRejectsWhatIsNotListed)
{
	elk_health_t	h;

	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_ERR_INVALID);	/* none yet */
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_ENDPOINT, "nope", &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_REMOTE, "nope", &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health(ts_ctx, (elk_object_kind_t)7, "x", &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_DEVICE, "x", &h), ELK_ERR_INVALID);	/* a device has no health */
	ASSERT_EQ(elk_health(NULL, ELK_OBJECT_REMOTE, "x", &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_REMOTE, NULL, &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health(ts_ctx, ELK_OBJECT_REMOTE, "x", NULL), ELK_ERR_INVALID);
	ASSERT_EQ(health_state_name((elk_state_t)9), "unknown");
}

TEST(HealthRemoteGoesDownWhileTheOtherStaysUp)
{
	elk_t*			plc = NULL;
	const char*		plc_endpoint;
	elk_client_options_t	o = { 0 };
	elk_health_t		h;

	ASSERT_EQ(elk_create(&plc), ELK_OK);
	DEFER(ts_defer_destroy, &plc);
	ASSERT_EQ(elk_add_device(plc, &(elk_device_t){ .name = "plc", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_point(plc, "plc", &(elk_point_t){ .name = "pt1", .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 3), .type = ELK_TYPE_U16 }),
		  ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(plc, "plc", "ep"), ELK_OK);
	plc_endpoint = serve(plc, "ep");
	ASSERT(plc_endpoint != NULL);
	{
		elk_endpoint_t	so;

		ASSERT_EQ(elk_get_endpoint_options(plc, plc_endpoint, &so), ELK_OK);
		o.link.tcp.port = so.link.tcp.port;
	}
	o.timeout_ms = 500;
	ASSERT_EQ(elk_add_remote(ts_ctx, "alive", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);
	o.link.tcp.port = ts_free_port();			/* nothing listens there */
	ASSERT_EQ(elk_add_remote(ts_ctx, "gone", &o, &ELK_MODBUS_UNIT(1)), ELK_OK);

	/* Nothing was asked yet: neither is known to be up or down. */
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_STARTING);
	ASSERT_EQ(h.changes, 0);

	ASSERT_EQ(ts_remote_write16(ts_ctx, "alive", 0, ELK_MODBUS_HOLDING, 3, 1), ELK_OK);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "gone", 0, ELK_MODBUS_HOLDING, 3, 1), ELK_OK);
	for (u32 i = 0; i < 300; i++)
	{
		elk_health_t	a, b;

		(void)elk_step(plc, 0);
		(void)elk_step(ts_ctx, 10);
		ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &a), ELK_OK);
		ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 1, &b), ELK_OK);
		if (a.state == ELK_STATE_UP &&
		    b.state == ELK_STATE_DOWN)
			break;
	}
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_OK);
	ASSERT_EQ(h.name, "alive");
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.detail, "");
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_REMOTE, 1, &h), ELK_OK);
	ASSERT_EQ(h.name, "gone");
	ASSERT_EQ(h.state, ELK_STATE_DOWN);
	ASSERT_EQ(h.changes, 1);
	ASSERT(h.detail[0] != '\0');
}

/* One FC 03 over a new connection to the endpoint, stepped here: true when the register reads back. */
static bool
read_register(elk_t* ctx, u16 port, u16 expect)
{
	const u8	request[] = { 3, 0, 0, 0, 1 };
	u8		reply[MODBUS_MAX_PDU];
	u32		len = 0;
	u16		tid = ts_next_tid();
	int		fd = ts_connect_loopback(port, AF_INET, 1000);
	bool		ok = false;

	if (fd < 0)
		return false;
	for (u32 i = 0; i < 3; i++)
		(void)elk_step(ctx, 5);		/* accepts */
	if (ts_mbap_send(fd, 1, tid, request, sizeof(request)))
	{
		for (u32 i = 0; i < 20 && !ok; i++)
		{
			(void)elk_step(ctx, 5);
			ok = ts_mbap_recv(fd, 1, tid, reply, &len, 20) &&
			     len == 4 &&
			     reply[0] == 3 &&
			     ((reply[2] << 8) | reply[3]) == expect;
		}
	}
	close(fd);
	return ok;
}

TEST(RestartDropsTheClientsAndServesAgainOnTheSamePort)
{
	elk_endpoint_t	so = { 0 };
	elk_endpoint_t	after;
	const char*		e;
	elk_health_t		h;
	seen_t			seen = { 0 };
	int			client;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT(ts_add_u16_points(ts_ctx, "d", ELK_MODBUS_HOLDING, 1, 77));
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	so.name   = "front";
	so.link.tcp.port = ts_free_port();
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &so, &e), ELK_OK);
	ASSERT_EQ(elk_set_state_hook(ts_ctx, on_state, &seen), ELK_OK);
	ASSERT(read_register(ts_ctx, so.link.tcp.port, 77));

	client = ts_connect_loopback(so.link.tcp.port, AF_INET, 1000);
	ASSERT(client >= 0);
	DEFER(ts_defer_close_fd, &client);
	for (u32 i = 0; i < 3; i++)
		(void)elk_step(ts_ctx, 5);
	ASSERT_EQ(elk_endpoint_restart(ts_ctx, e, NULL), ELK_OK);
	ASSERT(ts_wait_eof(client, 1000));		/* the open connection was closed */
	ASSERT(read_register(ts_ctx, so.link.tcp.port, 77));	/* and the same port serves again */
	ASSERT_EQ(elk_get_endpoint_options(ts_ctx, e, &after), ELK_OK);
	ASSERT_EQ(after.link.tcp.port, so.link.tcp.port);

	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.changes, 3);		/* up, stopped, up: the history stays */
	ASSERT_EQ(seen.count, 2);
	ASSERT_EQ(seen.to[0], ELK_STATE_STOPPED);
	ASSERT_EQ(seen.to[1], ELK_STATE_UP);
	ASSERT_EQ(seen.changes[1], 3);
}

TEST(RestartResetStartsTheHistoryAfresh)
{
	const char*	e;
	const char*	other;
	elk_health_t	h;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "back"), ELK_OK);
	e = serve(ts_ctx, "front");
	other = serve(ts_ctx, "back");
	ASSERT_MSG(e != NULL && other != NULL, "%s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_endpoint_restart(ts_ctx, e, &(elk_restart_options_t){ .reset = true }), ELK_OK);
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.changes, 1);		/* a fresh history: starting to up */
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 1, &h), ELK_OK);
	ASSERT_EQ(h.changes, 1);		/* the other endpoint is not touched */
}

TEST(RestartRevivesAStoppedEndpointAndRefusesWhatIsNotOne)
{
	const char*	e;
	elk_health_t	h;

	ASSERT_EQ(elk_endpoint_restart(NULL, NULL, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	e = serve(ts_ctx, "front");
	ASSERT_MSG(e != NULL, "%s", elk_last_error(ts_ctx));
	(void)elk_stop_endpoint(ts_ctx, e);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_STOPPED);
	ASSERT_EQ(elk_endpoint_restart(ts_ctx, e, NULL), ELK_OK);
	ASSERT_EQ(elk_step(ts_ctx, 0), ELK_OK);
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);
}

TEST(EndpointHeldClosedByARestartFaultIsDownUntilItReopens)
{
	const char*	e;
	elk_fault_t	fault = { 0 };
	elk_endpoint_t o;
	elk_health_t	h;
	seen_t		seen = { 0 };
	const u8	request[] = { 3, 0, 0, 0, 1 };
	u16		tid = ts_next_tid();
	int		client;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT(ts_add_u16_points(ts_ctx, "d", ELK_MODBUS_HOLDING, 1, 5));
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	e = serve(ts_ctx, "front");
	ASSERT_MSG(e != NULL, "%s", elk_last_error(ts_ctx));
	ASSERT_EQ(elk_get_endpoint_options(ts_ctx, e, &o), ELK_OK);
	fault.down_ms = 300;
	fault.kind = ELK_FAULT_RESTART;
	ASSERT_EQ(elk_set_fault(ts_ctx, TS_ENDPOINT(e), &fault), ELK_OK);
	ASSERT_EQ(elk_set_state_hook(ts_ctx, on_state, &seen), ELK_OK);

	client = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	ASSERT(client >= 0);
	DEFER(ts_defer_close_fd, &client);
	for (u32 i = 0; i < 3; i++)
		(void)elk_step(ts_ctx, 5);
	ASSERT(ts_mbap_send(client, 1, tid, request, sizeof(request)));
	for (u32 i = 0; i < 5; i++)
		(void)elk_step(ts_ctx, 5);
	ASSERT(ts_wait_eof(client, 1000));		/* the reply was not written: the connection closed */

	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_DOWN);
	ASSERT_EQ(h.detail, "closed by a restart fault");
	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(seen.from[0], ELK_STATE_UP);
	ASSERT_EQ(seen.to[0], ELK_STATE_DOWN);

	for (u32 i = 0; i < 200 && h.state != ELK_STATE_UP; i++)
	{
		(void)elk_step(ts_ctx, 10);
		ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	}
	ASSERT_EQ(h.state, ELK_STATE_UP);		/* the listener is back */
	ASSERT_EQ(h.changes, 3);			/* up, down, up */
	ASSERT_EQ(seen.count, 2);
	ASSERT_EQ(seen.to[1], ELK_STATE_UP);
}

/* One FC 03 of register 0 as a datagram to a UDP endpoint, stepped here: true when it reads back `expect`. */
static bool
read_register_udp(elk_t* ctx, u16 port, u16 expect)
{
	const u8	request[] = { 3, 0, 0, 0, 1 };
	u8		reply[MODBUS_MAX_PDU];
	u32		len = 0;
	u16		tid = ts_next_tid();
	int		fd = ts_udp_loopback(port, AF_INET, 1000);
	bool		ok = false;

	if (fd < 0)
		return false;
	if (ts_mbap_send(fd, 1, tid, request, sizeof(request)))
	{
		for (u32 i = 0; i < 20 && !ok; i++)
		{
			(void)elk_step(ctx, 5);
			ok = ts_udp_mbap_recv(fd, 1, tid, reply, &len, 20) &&
			     len == 4 &&
			     ((reply[2] << 8) | reply[3]) == expect;
		}
	}
	close(fd);
	return ok;
}

TEST(RestartReopensAUdpEndpointOnTheSamePort)
{
	elk_endpoint_t	so = { 0 };
	const char*		e;
	elk_health_t		h;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT(ts_add_u16_points(ts_ctx, "d", ELK_MODBUS_HOLDING, 1, 31));
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "dgram"), ELK_OK);
	so.name        = "dgram";
	so.link.kind = ELK_LINK_UDP; so.framing = ELK_FRAMING_MODBUS_MBAP;
	so.link.udp.port      = ts_free_port();
	ASSERT_MSG(ts_endpoint_create(ts_ctx, &so, &e) == ELK_OK, "%s", elk_last_error(ts_ctx));
	ASSERT(read_register_udp(ts_ctx, so.link.udp.port, 31));
	ASSERT_EQ(elk_endpoint_restart(ts_ctx, e, NULL), ELK_OK);
	ASSERT(read_register_udp(ts_ctx, so.link.udp.port, 31));
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.changes, 3);
}

#if WITH_TLS && !defined(_WIN32)	/* the TLS client is a forked process */
#define TLS_CA		"tests/tls/ca.pem"
#define TLS_CERT	"tests/tls/server.pem"
#define TLS_KEY		"tests/tls/server.key"
#define TLS_CLIENT_CERT	"tests/tls/client.pem"
#define TLS_CLIENT_KEY	"tests/tls/client.key"

static bool
copy_file(const char* from, const char* to)
{
	char	buf[4096];
	FILE*	in = fopen(from, "rb");
	FILE*	out = fopen(to, "wb");
	size_t	n;
	bool	ok = in && out;

	while (ok && (n = fread(buf, 1, sizeof(buf), in)) > 0)
		ok = fwrite(buf, 1, n, out) == n;
	if (in)
		fclose(in);
	if (out)
		fclose(out);
	return ok;
}

/* One FC 03 over TLS from a forked client (it blocks in the handshake), while this process steps the context. */
static bool
read_register_tls(elk_t* ctx, u16 port, u16 expect)
{
	const u8	request[] = { 3, 0, 0, 0, 1 };
	pid_t		pid = fork();
	u64		deadline = os_now_ms() + 5000;
	int		status = 0;

	if (pid < 0)
		return false;
	if (pid == 0)
	{
		tls_client_t	client = { .fd = -1, .ssl = NULL };
		u8		frame[260];
		u8		raw[7 + 4];
		u32		n = ts_mbap_encode(frame, 1, 7, request, sizeof(request));
		bool		ok;

		ok = tls_client_open(port, TLS_CLIENT_CERT, TLS_CLIENT_KEY, TLS_CA, &client) &&
		     tls_client_write_all(&client, frame, n) &&
		     tls_client_read_exact(&client, raw, sizeof(raw)) &&
		     raw[7] == 3 &&
		     (u16)((raw[9] << 8) | raw[10]) == expect;
		tls_client_close(&client);
		_exit(ok ? 0 : 1);
	}
	while (os_now_ms() < deadline)
	{
		(void)elk_step(ctx, 1);
		if (waitpid(pid, &status, WNOHANG) == pid)
			return WIFEXITED(status) && WEXITSTATUS(status) == 0;
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return false;
}

TEST(RestartTlsEndpointFailsWithoutItsCertificateAndSucceedsOnceItIsBack)
{
	elk_endpoint_t	so = { 0 };
	const char*		e;
	elk_health_t		h;
	char			cert[64];
	char			key[64];

	ASSERT(ts_temp_file(cert, sizeof(cert), "/tmp/elk-health-cert-XXXXXX"));
	DEFER(ts_defer_unlink, cert);
	ASSERT(ts_temp_file(key, sizeof(key), "/tmp/elk-health-key-XXXXXX"));
	DEFER(ts_defer_unlink, key);
	ASSERT(copy_file(TLS_CERT, cert) && copy_file(TLS_KEY, key));
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT(ts_add_u16_points(ts_ctx, "d", ELK_MODBUS_HOLDING, 1, 64));
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "secure"), ELK_OK);
	so.name                             = "secure";
	so.link.tcp.port                           = ts_free_port();
	so.link.tcp.tls.enabled                    = true;
	so.link.tcp.tls.certificate                = cert;
	so.link.tcp.tls.private_key                = key;
	so.link.tcp.tls.ca_certificate             = TLS_CA;
	so.link.tcp.tls.optional_client_certificate = false;
	ASSERT_MSG(ts_endpoint_create(ts_ctx, &so, &e) == ELK_OK, "%s", elk_last_error(ts_ctx));
	ASSERT(read_register_tls(ts_ctx, so.link.tcp.port, 64));

	ASSERT_EQ(elk_endpoint_restart(ts_ctx, e, NULL), ELK_OK);		/* the files are there: it serves again */
	ASSERT(read_register_tls(ts_ctx, so.link.tcp.port, 64));

	ASSERT_EQ(unlink(cert), 0);
	ASSERT(elk_endpoint_restart(ts_ctx, e, NULL) != ELK_OK);
	ASSERT(strstr(elk_last_error(ts_ctx), "cannot reopen") != NULL);
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_STOPPED);
	ASSERT(elk_endpoint_restart(ts_ctx, e, NULL) != ELK_OK);		/* closed twice, still safe, still refused */

	ASSERT(copy_file(TLS_CERT, cert));
	ASSERT_EQ(elk_endpoint_restart(ts_ctx, e, NULL), ELK_OK);		/* the retry works */
	ASSERT(read_register_tls(ts_ctx, so.link.tcp.port, 64));
	ASSERT_EQ(ts_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);
}
#endif

/* One HTTP request on loopback while stepping the context; the whole response in out. */
static bool
http_get_stepping(elk_t* ctx, u16 port, const char* path, char* out, size_t cap)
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
	for (u32 i = 0; i < 20 && len == 0; i++)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)elk_step(ctx, 5);
		if (poll(&pfd, 1, 0) > 0)
		{
			ssize_t n = recv(fd, out, cap - 1, 0);

			if (n > 0)
				len = (size_t)n;
		}
	}
	out[len] = '\0';
	close(fd);
	return len > 0;
}

TEST(ReadyzAndMetricsReportNotReadyWhileARestartFaultHoldsTheEndpointDown)
{
	const char*	e;
	elk_fault_t	fault = { 0 };
	elk_endpoint_t o = { 0 };
	const u8	request[] = { 3, 0, 0, 0, 1 };
	char		body[4096];
	u16		http_port = ts_free_port();
	int		client;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_device_t){ .name = "d", .ids = { ELK_MODBUS_UNIT(1) } }), ELK_OK);
	ASSERT(ts_add_u16_points(ts_ctx, "d", ELK_MODBUS_HOLDING, 1, 5));
	ASSERT_EQ(elk_device_add_endpoint(ts_ctx, "d", "front"), ELK_OK);
	o.name           = "front";
	o.link.tcp.port         = ts_free_port();
	o.http_address = "127.0.0.1";
	o.http_port    = http_port;
	ASSERT_EQ(ts_endpoint_create(ts_ctx, &o, &e), ELK_OK);
	fault.down_ms = 400;
	fault.kind = ELK_FAULT_RESTART;
	ASSERT_EQ(elk_set_fault(ts_ctx, TS_ENDPOINT(e), &fault), ELK_OK);

	ASSERT(http_get_stepping(ts_ctx, http_port, "/readyz", body, sizeof(body)));
	ASSERT(strstr(body, "HTTP/1.1 200") != NULL);

	client = ts_connect_loopback(o.link.tcp.port, AF_INET, 1000);
	ASSERT(client >= 0);
	DEFER(ts_defer_close_fd, &client);
	for (u32 i = 0; i < 3; i++)
		(void)elk_step(ts_ctx, 5);
	ASSERT(ts_mbap_send(client, 1, ts_next_tid(), request, sizeof(request)));
	for (u32 i = 0; i < 5; i++)
		(void)elk_step(ts_ctx, 5);
	ASSERT(ts_wait_eof(client, 1000));

	/* The HTTP listener is its own socket: it keeps answering while the Modbus one is closed. */
	ASSERT(http_get_stepping(ts_ctx, http_port, "/readyz", body, sizeof(body)));
	ASSERT(strstr(body, "HTTP/1.1 503") != NULL);
	ASSERT(http_get_stepping(ts_ctx, http_port, "/metrics", body, sizeof(body)));
	ASSERT(strstr(body, "\nelk_ready 0\n") != NULL);

	for (u32 i = 0; i < 200; i++)
	{
		if (http_get_stepping(ts_ctx, http_port, "/readyz", body, sizeof(body)) &&
		    strstr(body, "HTTP/1.1 200") != NULL)
			break;
		(void)elk_step(ts_ctx, 10);
	}
	ASSERT(strstr(body, "HTTP/1.1 200") != NULL);	/* the listener is back */
}
