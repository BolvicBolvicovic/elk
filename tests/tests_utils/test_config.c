#include "tests/tests_utils/test_config.h"
#include "api/elk_internal.h"
#include "tests/tests_utils/test_support.h"
#include "vtest.h"
#include "vlib/arena.h"
#include <stdio.h>

bool
ts_load_config_text(const char* text, config_t* config, char* err, u32 err_size)
{
	arena_t*	persist = ARENA_ALLOC();	/* kept: config points into it (a test may load hundreds) */
	arena_t*	scratch = ARENA_ALLOC();
	bool		ok      = config_load(persist, scratch, text, NULL, NULL, 0, 0, config);

	if (!ok)
		snprintf(err, err_size, "%s", config->error);
	arena_release(scratch);
	return ok;
}

bool
ts_load_devices(const char* text, ts_loaded_t* out, char* err, u32 err_size)
{
	elk_t*	ctx = NULL;

	memset(out, 0, sizeof(*out));
	if (elk_create(&ctx) != ELK_OK ||
	    elk_load_config(ctx, ELK_CONFIG_TEXT, text, NULL) != ELK_OK)
	{
		snprintf(err, err_size, "%s", ctx ? elk_last_error(ctx) : "cannot create a context");
		elk_destroy(ctx);
		return false;
	}
	out->device_count = (u32)ts_device_count(ctx);
	for (u32 i = 0; i < out->device_count; i++)
		out->devices[i] = find_device_named(ctx, ts_device_at(ctx, i));
	return true;
}
