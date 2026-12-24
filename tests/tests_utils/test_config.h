#ifndef TESTS_TESTS_UTILS_TEST_CONFIG_H
#define TESTS_TESTS_UTILS_TEST_CONFIG_H

#include "config/config.h"
#include "device/device.h"
#include "elk.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/* Loads config text (through a temporary file) into `config`. On failure, `err` gets the
 * config's error message. The arena `config` points into is kept on purpose. */
bool	ts_load_config_text(const char* text, config_t* config, char* err, u32 err_size);

/* Loads a config and builds it into *ctx, which it replaces: elk_load_config() in a context of its own,
 * then elk_build() of what that returned with check_only, so *ctx holds the devices and remotes of the
 * config and no endpoint is open (start one with elk_add_endpoint() on `loaded->endpoints`). The
 * loading context is kept, since `loaded` borrows from it. `loaded` may be NULL. On failure the
 * message is ts_load_error(), whether the load or the build failed. */
elk_result_t	ts_load_config(elk_t** ctx, elk_config_source_t source, const char* path_or_text, elk_options_t* loaded);

/* Under a faked clock (ts_line_start() in test_support.h): builds a config text and starts its first endpoint. */
bool		ts_sim_start(elk_t** ctx, const char* config);
void		ts_sim_stop(void* ctx);		/* arg: a elk_t**, reset to NULL */

/* The message of the last ts_load_config() failure. */
const char*	ts_load_error(void);

typedef struct ts_loaded_t ts_loaded_t;

/** @brief The devices a config gave a context, in file order. */
struct ts_loaded_t
{
	u32		device_count;
	device_t*	devices[ELK_MAX_DEVICES];
};

/* Loads config text with elk_load_config() and builds it with elk_build() (check only, so no endpoint
 * listens), the public path, and returns the devices of the context. On failure, `err` gets the
 * message. The context is kept on purpose. */
bool	ts_load_devices(const char* text, ts_loaded_t* out, char* err, u32 err_size);

#endif
