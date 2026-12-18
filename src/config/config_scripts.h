/**
 * @file
 * @brief Compiles the script text of an elk_options_t: machines, point actions and defined actions.
 */
#ifndef CONFIG_SCRIPTS_H
#define CONFIG_SCRIPTS_H

#include "config/form.h"
#include "device/action.h"
#include "device/device.h"

typedef struct script_action_t script_action_t;
typedef struct script_set_t script_set_t;

/** @brief The on-read or on-write action of one point, as text. */
struct script_action_t
{
	const char*	point;	/**< name of a point of the device */
	action_event_t	event;
	const char*	body;	/**< what follows `on-read` or `on-write` in a config */
};

/** @brief The scripts of one device whose points exist already. */
struct script_set_t
{
	device_t*		dev;
	const char* const*	machines;	/**< the text of one (machine ...) form each */
	u32			machine_count;
	const script_action_t*	actions;
	u32			action_count;
	u64			seed;		/**< seeds the machines, like the (seed N) of the endpoint that serves the device */
};

/**
 * @brief Compiles the scripts of `set` into its device, as the config loader does for a device.
 *
 * Every text is read as data with the s7 reader and never evaluated. `defines` are the
 * `(define-action ...)` forms a point action may name. `remotes` are the names (and `remote_mqtt`
 * the MQTT ones, by bit) a statement may name. On failure returns false and writes a message with
 * the position inside the failing text (`line LINE: ...`) to `error`; the device may then hold part
 * of what was compiled, so the caller discards it.
 */
bool	config_scripts_apply(arena_t* scratch, const char* const* defines, u32 define_count,
			     const char (*remotes)[REMOTE_NAME_MAX], u32 remote_count, u8 remote_mqtt,
			     const script_set_t* set, char* error, size_t error_size);

#endif
