#include "tests/tests_utils/test_config.h"
#include "tests/tests_utils/test_support.h"
#include "vtest.h"
#include "vlib/arena.h"
#include <stdio.h>

bool
ts_load_config_text(const char* text, config_t* config, char* err, u32 err_size)
{
	ts_server_t	file = { 0 };
	arena_t*	persist = ARENA_ALLOC();	/* kept: config points into it (a test may load hundreds) */
	arena_t*	scratch = ARENA_ALLOC();
	bool		ok;

	if (!ts_write_config(&file, "/tmp/mogbus-test-XXXXXX", text))
	{
		snprintf(err, err_size, "cannot create a temporary config file");
		arena_release(scratch);
		return false;
	}
	ok = config_load(persist, scratch, file.config, config);
	if (!ok)
		snprintf(err, err_size, "%s", config->error);
	ts_defer_unlink(file.config);	/* the callback itself: removes the file now */
	arena_release(scratch);
	return ok;
}
