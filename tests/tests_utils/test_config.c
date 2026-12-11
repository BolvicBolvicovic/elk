#include "tests/tests_utils/test_config.h"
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
