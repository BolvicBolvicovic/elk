/**
 * @file
 * @brief Parser for (device ...) forms.
 */
#ifndef CONFIG_DEVICE_H
#define CONFIG_DEVICE_H

#include "config/form.h"
#include "device/device.h"

/**
 * @brief Turns one (device ...) form into a device allocated in `arena`.
 *
 * Machines are compiled and their point references checked, but seeded and finalized only
 * after the whole config is read, when the server seed is known. On failure returns false and
 * ctx->err says what is wrong.
 */
bool	config_parse_device(form_ctx_t* ctx, s7_pointer form, arena_t* arena,
			    u64 start_ms, device_t** out);

/**
 * @brief Applies the forms of a (device ...) body (and top-level (define-action ...) forms) to an
 *        existing device.
 *
 * Like config_parse_device() it compiles and checks machines and actions and finalizes them. The
 * forms before a failing one stay applied; machines added by a failing call are dropped and the
 * earlier ones keep running. (unit-id), (any-unit) and (servers) are rejected. `forms` is the s7
 * list of forms. On failure returns false and ctx->err says what is wrong.
 */
bool	config_device_add_forms(form_ctx_t* ctx, s7_pointer forms, device_t* dev);

/** @brief True for the function codes mogbus implements, which (function-code ...) cannot redefine. */
bool	config_fc_is_builtin(u8 fc);

#endif
