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
 * after the whole config is read, when the endpoint seed is known. On failure returns false and
 * ctx->err says what is wrong.
 */
bool	config_parse_device(form_ctx_t* ctx, s7_pointer form, arena_t* arena,
			    u64 start_ms, device_t** out);

/**
 * @brief Parses one item form of a (device ...) section, such as a (function ...), into `dev`.
 *
 * It is what config_parse_device() does for every item; a (function ...) is added to the device
 * and its statements are queued for config_action_compile().
 */
bool	config_device_item(form_ctx_t* ctx, s7_pointer item, device_t* dev);

/** @brief True for the function codes elk implements, which (function ...) cannot redefine. */
bool	config_fc_is_builtin(u8 fc);

#endif
