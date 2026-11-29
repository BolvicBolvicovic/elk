/* Declaring remotes with the C API only (no config, no sockets): names, limits, option checks and
 * the state a remote reports before it has been asked anything. */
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
