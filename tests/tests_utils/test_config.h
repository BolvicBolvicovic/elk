#ifndef TESTS_TESTS_UTILS_TEST_CONFIG_H
#define TESTS_TESTS_UTILS_TEST_CONFIG_H

#include "config/config.h"
#include "vlib/c_types.h"
#include <stdbool.h>

/* Loads config text (through a temporary file) into `config`. On failure, `err` gets the
 * config's error message. The arena `config` points into is kept on purpose. */
bool	ts_load_config_text(const char* text, config_t* config, char* err, u32 err_size);

#endif
