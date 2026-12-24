#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_internal.h"
#include "tests/tests_utils/test_support.h"
#include "vtest.h"
#include "vlib/arena.h"
#include "os/os_time.h"
#include <stdio.h>
#include <unistd.h>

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

static char	load_error[4096];

const char*
ts_load_error(void)
{
	return load_error;
}

elk_result_t
ts_load_config(elk_t** ctx, elk_config_source_t source, const char* path_or_text, elk_options_t* loaded)
{
	elk_t*		loader = NULL;
	elk_options_t	local;
	elk_result_t	result;

	load_error[0] = '\0';
	if (!loaded)
		loaded = &local;
	result = elk_create(&loader);
	if (result == ELK_OK)
		result = elk_load_config(loader, source, path_or_text, loaded);
	if (result != ELK_OK)
	{
		snprintf(load_error, sizeof(load_error), "%s", loader ? elk_last_error(loader) : "cannot create a context");
		if (!loader)
			return result;
		elk_destroy(loader);
		return result;
	}
	/* What `loaded` returned borrows from the loader, which therefore lives on. */
	elk_destroy(*ctx);
	*ctx = NULL;
	local = *loaded;
	local.check_only = true;
	result = elk_build(&local, ctx);
	if (result != ELK_OK)
		snprintf(load_error, sizeof(load_error), "%s", elk_last_error(NULL));
	return result;
}

bool
ts_load_devices(const char* text, ts_loaded_t* out, char* err, u32 err_size)
{
	elk_t*		ctx = NULL;

	memset(out, 0, sizeof(*out));
	if (ts_load_config(&ctx, ELK_CONFIG_TEXT, text, NULL) != ELK_OK)
	{
		snprintf(err, err_size, "%s", ts_load_error());
		return false;
	}
	out->device_count = (u32)ts_device_count(ctx);
	for (u32 i = 0; i < out->device_count; i++)
		out->devices[i] = ts_device(ctx, ts_device_at(ctx, i));
	return true;
}

bool
ts_sim_start(elk_t** ctx, const char* config)
{
	char		path[64];
	elk_options_t	loaded;
	const char*	endpoint = NULL;
	FILE*		file;
	elk_result_t	rc;

	os_clock_fake();
	if (!ts_temp_file(path, sizeof(path), "/tmp/elk-sim-XXXXXX") ||
	    !(file = fopen(path, "wb")))
		return false;
	fputs(config, file);
	fclose(file);
	rc = ts_load_config(ctx, ELK_CONFIG_FILE, path, &loaded);
	unlink(path);
	return rc == ELK_OK &&
	       ts_endpoint_create_from_config(*ctx, &loaded, &endpoint) == ELK_OK;
}

void
ts_sim_stop(void* arg)
{
	elk_t** ctx = arg;

	elk_destroy(*ctx);
	*ctx = NULL;
	os_clock_real();
}
