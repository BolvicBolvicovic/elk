/**
 * @file
 * @brief Parser for (fault ...) forms.
 */
#ifndef CONFIG_FAULT_H
#define CONFIG_FAULT_H

#include "config/form.h"
#include "device/fault.h"

typedef enum config_fault_scope_t config_fault_scope_t;

/** @brief Where a (fault ...) form stands: what it may contain. */
enum config_fault_scope_t
{
	CONFIG_FAULT_DEVICE,	/**< in a (device ...): `(kind custom)` is valid */
	CONFIG_FAULT_STATE,	/**< in a machine state overlay */
	CONFIG_FAULT_ENDPOINT,	/**< in an (endpoint ...): `(delay-ms N)` of a restart is valid */
};

/**
 * @brief Parses one (fault ...) form into `set`, using the same rules for device-level faults
 *        and machine state overlays.
 *
 * With CONFIG_FAULT_DEVICE `(kind custom)` is valid: the fault is then queued for
 * config_action_compile() instead of stored in `set`. `owner` describes the enclosing form in
 * messages, for example "device" or "machine 'm', state 'idle'".
 */
bool	config_parse_fault(form_ctx_t* ctx, s7_pointer item, fault_set_t* set,
			   config_fault_scope_t scope, const char* owner);

/**
 * @brief Parses one (fault ...) form of a (endpoint ...) into `set` with config_parse_fault(), accepting the kinds
 *        delay, drop, disconnect, corrupt (mode pdu only) and restart, at most one per kind.
 *
 * Whether disconnect fits the endpoint's mode is the caller's check.
 */
bool	config_parse_endpoint_fault(form_ctx_t* ctx, s7_pointer item, fault_set_t* set);

#endif
