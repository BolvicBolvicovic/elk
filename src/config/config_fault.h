/**
 * @file
 * @brief Parser for (fault ...) forms.
 */
#ifndef CONFIG_FAULT_H
#define CONFIG_FAULT_H

#include "config/form.h"
#include "device/fault.h"

/**
 * @brief Parses one (fault ...) form into `set`, using the same rules for device-level faults
 *        and machine state overlays.
 *
 * `custom` is true where `(kind custom)` is valid (a device, not a machine state overlay): the
 * fault is then queued for config_action_compile() instead of stored in `set`. `owner` describes the enclosing form in messages, for example "device" or "machine 'm',
 * state 'idle'".
 */
bool	config_parse_fault(form_ctx_t* ctx, s7_pointer item, fault_set_t* set,
			   bool custom, const char* owner);

/**
 * @brief Parses one (fault ...) form of a (endpoint ...) into `set` with config_parse_fault(), accepting the kinds
 *        delay, drop, disconnect and corrupt (mode pdu only), at most one per kind.
 *
 * Whether disconnect fits the endpoint's mode is the caller's check.
 */
bool	config_parse_endpoint_fault(form_ctx_t* ctx, s7_pointer item, fault_set_t* set);

#endif
