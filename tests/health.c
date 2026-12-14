/* elk_health_at(): the state of each endpoint and remote, so that one link going down shows while the
 * others stay up. */
#include "vtest.h"
#include "elk.h"
#include "tests/tests_utils/test_support.h"
#include <string.h>

TS_CONTEXT_PER_TEST(ts_ctx)

static elk_endpoint_t*
serve(elk_t* ctx, const char* id)
{
	elk_endpoint_options_t	so = elk_endpoint_options_defaults();
	elk_endpoint_t*		endpoint = NULL;

	so.id   = id;
	so.port = ts_free_port();
	if (elk_endpoint_create(ctx, &so, &endpoint) != ELK_OK)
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
	elk_endpoint_t*	e;
	elk_device_t*	dev;

	ASSERT_EQ(elk_set_state_hook(NULL, on_state, &seen), ELK_ERR_INVALID);
	ASSERT_EQ(elk_set_state_hook(ts_ctx, on_state, &seen), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "d", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(dev, "front"), ELK_OK);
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
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	(void)elk_step(ts_ctx, 0);
	ASSERT_EQ(seen.count, 1);

	elk_endpoint_stop(e);		/* never locks, so it reports nothing itself */
	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(seen.count, 2);
	ASSERT_EQ(seen.from[1], ELK_STATE_UP);
	ASSERT_EQ(seen.to[1], ELK_STATE_STOPPED);
	ASSERT_EQ(seen.changes[1], 2);
	ASSERT_EQ(seen.detail[1], "stopped");

	/* A removed hook hears nothing; a hook installed later hears only what comes after. */
	ASSERT_EQ(elk_set_state_hook(ts_ctx, NULL, NULL), ELK_OK);
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 } }, "e", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(dev, "back"), ELK_OK);
	ASSERT(serve(ts_ctx, "back") != NULL);
	ASSERT_EQ(seen.count, 2);
}

TEST(StateHookReportsARemoteGoingDown)
{
	seen_t			seen = { 0 };
	elk_client_options_t	o = elk_client_options_defaults();
	elk_health_t		h;

	o.port       = ts_free_port();		/* nothing listens there */
	o.timeout_ms = 500;
	ASSERT_EQ(elk_set_state_hook(ts_ctx, on_state, &seen), ELK_OK);
	ASSERT_EQ(elk_context_add_remote(ts_ctx, "gone", &o, 1), ELK_OK);
	ASSERT_EQ(seen.count, 0);		/* starting is where it begins, not a change */

	ASSERT_EQ(ts_remote_write16(ts_ctx, "gone", 0, ELK_HOLDING, 3, 1), ELK_OK);
	for (u32 i = 0; i < 300 && seen.count == 0; i++)
		(void)elk_step(ts_ctx, 10);
	ASSERT_EQ(seen.count, 1);
	ASSERT_EQ(seen.kind[0], ELK_OBJECT_REMOTE);
	ASSERT_EQ(seen.name[0], "gone");
	ASSERT_EQ(seen.from[0], ELK_STATE_STARTING);
	ASSERT_EQ(seen.to[0], ELK_STATE_DOWN);
	ASSERT(seen.detail[0][0] != '\0');
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_OK);
	ASSERT_EQ(h.changes, seen.changes[0]);
}

TEST(HealthEndpointIsUpUntilItIsStopped)
{
	elk_health_t	h;
	elk_endpoint_t*	named;
	elk_endpoint_t*	second;
	elk_device_t*	dev;

	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "d", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(dev, "front"), ELK_OK);
	named = serve(ts_ctx, "front");
	ASSERT_EQ(elk_add_device(ts_ctx, &(elk_protocol_ids_t){ .modbus = { .address = 2 } }, "e", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(dev, "back"), ELK_OK);
	second = serve(ts_ctx, "back");
	ASSERT_MSG(named != NULL && second != NULL, "%s", elk_last_error(ts_ctx));

	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.kind, ELK_OBJECT_ENDPOINT);
	ASSERT_EQ(h.name, "front");
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.changes, 1);	/* STARTING to UP */
	ASSERT_EQ(h.detail, "");
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 1, &h), ELK_OK);
	ASSERT_EQ(h.name, "back");

	elk_endpoint_stop(named);
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_STOPPED);
	ASSERT_EQ(h.changes, 2);
	ASSERT_EQ(h.detail, "stopped");
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 1, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_UP);	/* the other one is not touched */
	ASSERT_EQ(elk_state_name(ELK_STATE_STOPPED), "stopped");
}

TEST(HealthRejectsWhatIsNotListed)
{
	elk_health_t	h;

	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_ENDPOINT, 0, &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health_at(ts_ctx, (elk_object_kind_t)7, 0, &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health_at(NULL, ELK_OBJECT_REMOTE, 0, &h), ELK_ERR_INVALID);
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, NULL), ELK_ERR_INVALID);
	ASSERT_EQ(elk_state_name((elk_state_t)9), "unknown");
}

TEST(HealthRemoteGoesDownWhileTheOtherStaysUp)
{
	elk_t*			plc = NULL;
	elk_endpoint_t*		plc_endpoint;
	elk_client_options_t	o = elk_client_options_defaults();
	elk_health_t		h;
	elk_device_t*		dev;

	ASSERT_EQ(elk_create(&plc), ELK_OK);
	DEFER(ts_defer_destroy, &plc);
	ASSERT_EQ(elk_add_device(plc, &(elk_protocol_ids_t){ .modbus = { .address = 1 } }, "plc", &dev), ELK_OK);
	ASSERT_EQ(elk_device_add_point(dev, &(elk_point_t){ .id.modbus = { ELK_HOLDING, 3 }, .type = ELK_TYPE_U16 }),
		  ELK_OK);
	ASSERT_EQ(elk_device_add_endpoint(dev, "ep"), ELK_OK);
	plc_endpoint = serve(plc, "ep");
	ASSERT(plc_endpoint != NULL);
	{
		elk_endpoint_options_t	so;

		ASSERT_EQ(elk_endpoint_options(plc_endpoint, &so), ELK_OK);
		o.port = so.port;
	}
	o.timeout_ms = 500;
	ASSERT_EQ(elk_context_add_remote(ts_ctx, "alive", &o, 1), ELK_OK);
	o.port = ts_free_port();			/* nothing listens there */
	ASSERT_EQ(elk_context_add_remote(ts_ctx, "gone", &o, 1), ELK_OK);

	/* Nothing was asked yet: neither is known to be up or down. */
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_OK);
	ASSERT_EQ(h.state, ELK_STATE_STARTING);
	ASSERT_EQ(h.changes, 0);

	ASSERT_EQ(ts_remote_write16(ts_ctx, "alive", 0, ELK_HOLDING, 3, 1), ELK_OK);
	ASSERT_EQ(ts_remote_write16(ts_ctx, "gone", 0, ELK_HOLDING, 3, 1), ELK_OK);
	for (u32 i = 0; i < 300; i++)
	{
		elk_health_t	a, b;

		(void)elk_step(plc, 0);
		(void)elk_step(ts_ctx, 10);
		ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &a), ELK_OK);
		ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 1, &b), ELK_OK);
		if (a.state == ELK_STATE_UP &&
		    b.state == ELK_STATE_DOWN)
			break;
	}
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 0, &h), ELK_OK);
	ASSERT_EQ(h.name, "alive");
	ASSERT_EQ(h.state, ELK_STATE_UP);
	ASSERT_EQ(h.detail, "");
	ASSERT_EQ(elk_health_at(ts_ctx, ELK_OBJECT_REMOTE, 1, &h), ELK_OK);
	ASSERT_EQ(h.name, "gone");
	ASSERT_EQ(h.state, ELK_STATE_DOWN);
	ASSERT_EQ(h.changes, 1);
	ASSERT(h.detail[0] != '\0');
}
