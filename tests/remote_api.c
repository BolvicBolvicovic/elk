/* Remotes with the C API only (no config): declaring them, names, limits, option checks, the state
 * a remote reports, and the host requests mogbus_remote_write()/mogbus_remote_read() queue. */
#include "vtest.h"
#include "mogbus.h"
#include "tests/tests_utils/test_support.h"
#include <stdio.h>
#include <string.h>

TEST(RemoteApiDeclaresAndReportsRemotes)
{
	mogbus_t*		ctx = NULL;
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_remote_info_t	info;

	ASSERT_EQ(mogbus_create(&ctx), MOGBUS_OK);
	DEFER(ts_defer_destroy, &ctx);
	o.port = 4242;
	ASSERT_EQ(mogbus_remote_count(ctx), 0);
	ASSERT_EQ(mogbus_context_add_remote(ctx, "plc", &o, 7), MOGBUS_OK);
	ASSERT_EQ(mogbus_remote_count(ctx), 1);
	ASSERT_EQ(mogbus_remote_info(ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(!info.ok && !info.has_replied && info.unit_id == 7 && info.sent == 0);
	ASSERT_EQ(info.endpoint, "tcp 127.0.0.1:4242");
	ASSERT_EQ(mogbus_remote_info_at(ctx, 0, &info) == MOGBUS_OK && strcmp(info.name, "plc") == 0);
	ASSERT_EQ(mogbus_remote_info_at(ctx, 1, &info), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_remote_info(ctx, "nope", &info), MOGBUS_ERR_INVALID);

	ASSERT_EQ(mogbus_context_add_remote(ctx, "plc", &o, 1), MOGBUS_ERR_INVALID);		/* duplicate */
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "already exists") != NULL);
	ASSERT_EQ(mogbus_context_add_remote(ctx, "bad name", &o, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_context_add_remote(ctx, "x", &o, 0), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_context_add_remote(ctx, NULL, &o, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_context_add_remote(ctx, "x", NULL, 1), MOGBUS_ERR_INVALID);
	o.host = "plc.example";
	ASSERT_EQ(mogbus_context_add_remote(ctx, "x", &o, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "IP address") != NULL);
	o.host = "127.0.0.1";
	o.port = 0;
	ASSERT_EQ(mogbus_context_add_remote(ctx, "x", &o, 1), MOGBUS_ERR_INVALID);
	o.port = 1;
	for (u32 i = 1; i < MOGBUS_MAX_REMOTES; i++)
	{
		char name[8];

		snprintf(name, sizeof(name), "r%u", i);
		ASSERT_EQ(mogbus_context_add_remote(ctx, name, &o, 1), MOGBUS_OK);
	}
	ASSERT_EQ(mogbus_context_add_remote(ctx, "one-too-many", &o, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "too many remotes") != NULL);
}

TEST(RemoteApiQueuesHostRequests)
{
	mogbus_t*		ctx = NULL;
	mogbus_t*		other = NULL;
	mogbus_device_t*	dev = NULL;
	mogbus_device_t*	stranger = NULL;
	mogbus_client_options_t	o = mogbus_client_options_defaults();
	mogbus_server_options_t	so = mogbus_server_options_defaults();
	mogbus_server_t*	silent = NULL;
	mogbus_remote_info_t	info;
	mogbus_point_t		reg = { .space = MOGBUS_HOLDING, .address = 7, .type = MOGBUS_TYPE_U16 };
	mogbus_point_t		bit = { .space = MOGBUS_COIL, .address = 6, .type = MOGBUS_TYPE_BOOL };
	mogbus_point_t		text = { .space = MOGBUS_HOLDING, .address = 20, .type = MOGBUS_TYPE_STRING,
					 .length = 2, .text = "ab" };

	ASSERT_EQ(mogbus_create(&ctx), MOGBUS_OK);
	DEFER(ts_defer_destroy, &ctx);
	ASSERT_EQ(mogbus_create(&other), MOGBUS_OK);
	DEFER(ts_defer_destroy, &other);
	ASSERT_EQ(mogbus_add_device(ctx, 1, "dev", &dev), MOGBUS_OK);
	ASSERT_EQ(mogbus_add_device(other, 1, "stranger", &stranger), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_point(dev, &reg), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_point(dev, &bit), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_point(dev, &text), MOGBUS_OK);
	ASSERT_EQ(mogbus_device_add_point(stranger, &reg), MOGBUS_OK);
	/* The PLC is a server that is never stepped: it accepts the connection and never answers. */
	so.port = ts_free_port();
	ASSERT_EQ(so.port != 0);
	ASSERT_EQ(mogbus_server_create(other, &so, &silent), MOGBUS_OK);
	o.port = so.port;
	o.timeout_ms = 60000;
	ASSERT_EQ(mogbus_context_add_remote(ctx, "plc", &o, 1), MOGBUS_OK);

	ASSERT_EQ(mogbus_remote_write(ctx, "plc", 0, MOGBUS_HOLDING, 3, 42), MOGBUS_OK);
	ASSERT_EQ(mogbus_remote_write(ctx, "plc", 2, MOGBUS_COIL, 4, 1), MOGBUS_OK);
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_INPUT, 3, dev, MOGBUS_HOLDING, 7), MOGBUS_OK);
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_DISCRETE, 2, dev, MOGBUS_COIL, 6), MOGBUS_OK);
	ASSERT_EQ(mogbus_remote_info(ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.queued + info.sent, 4);

	ASSERT_EQ(mogbus_remote_write(ctx, "nope", 0, MOGBUS_HOLDING, 3, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "nope") != NULL);
	ASSERT_EQ(mogbus_remote_write(ctx, "plc", 0, MOGBUS_INPUT, 3, 1), MOGBUS_ERR_INVALID);	/* read-only table */
	ASSERT_EQ(mogbus_remote_write(ctx, "plc", 0, MOGBUS_HOLDING, 65536, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_remote_write(ctx, "plc", 248, MOGBUS_HOLDING, 3, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_remote_write(ctx, NULL, 0, MOGBUS_HOLDING, 3, 1), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_INPUT, 3, dev, MOGBUS_HOLDING, 8), MOGBUS_ERR_INVALID);	/* no point */
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_INPUT, 3, dev, MOGBUS_COIL, 6), MOGBUS_ERR_INVALID);	/* register into a bit */
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_COIL, 3, dev, MOGBUS_HOLDING, 7), MOGBUS_ERR_INVALID);	/* bit into a register */
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_HOLDING, 3, dev, MOGBUS_HOLDING, 20), MOGBUS_ERR_INVALID);	/* string */
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_HOLDING, 3, stranger, MOGBUS_HOLDING, 7), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_remote_read(ctx, "plc", 0, MOGBUS_HOLDING, 3, NULL, MOGBUS_HOLDING, 7), MOGBUS_ERR_INVALID);
	ASSERT_EQ(mogbus_remote_info(ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.queued + info.sent, 4);

	/* The queue holds 16 behind the one in flight; the rest is refused and counted. */
	for (uint32_t i = 0; i < 13; i++)
		ASSERT_EQ(mogbus_remote_write(ctx, "plc", 0, MOGBUS_HOLDING, 3, (uint16_t)i), MOGBUS_OK);
	ASSERT_EQ(mogbus_remote_write(ctx, "plc", 0, MOGBUS_HOLDING, 3, 99), MOGBUS_ERR_INVALID);
	ASSERT_EQ(strstr(mogbus_last_error(ctx), "queue full") != NULL);
	ASSERT_EQ(mogbus_remote_info(ctx, "plc", &info), MOGBUS_OK);
	ASSERT_EQ(info.dropped, 1);
}
