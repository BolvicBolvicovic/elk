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

typedef struct ts_loaded_t ts_loaded_t;

/** @brief The devices a config gave a context, in file order. */
struct ts_loaded_t
{
	u32		device_count;
	device_t*	devices[ELK_MAX_DEVICES];
};

/* Loads config text into a new context with elk_load_config_text(), the public path, and returns
 * its devices. On failure, `err` gets the context's error message. The context is kept on purpose. */
bool	ts_load_devices(const char* text, ts_loaded_t* out, char* err, u32 err_size);

#endif
