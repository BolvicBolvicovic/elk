/**
 * @file
 * @brief Config loader: the parsed (endpoint ...) section and the device list.
 */
#ifndef CONFIG_H
#define CONFIG_H

#include "build_config.h"
#include "elk.h"
#include "vlib/c_types.h"
#include "vlib/arena.h"
#include "device/device.h"
#include "endpoint/endpoint.h"
#include "device/remote.h"
#include "os/os_serial.h"
#include <stdbool.h>

typedef struct config_t config_t;
/** @brief One (endpoint ...) section; defined inside config_t. */
typedef struct config_endpoint_t config_endpoint_t;

#define CONFIG_DEFAULT_FRAME_GAP_MS	20	/**< fallback when baud is unknown and no explicit gap is set */
#define CONFIG_DEFAULT_TLS_PORT		802	/**< IANA mbap-s; plaintext TCP stays on 1502 */
#define CONFIG_DEFAULT_MQTT_PORT	1883	/**< an MQTT endpoint without TLS */
#define CONFIG_DEFAULT_MQTT_TLS_PORT	8883	/**< an MQTT endpoint with TLS */

/**
 * @brief Everything read from a config file.
 *
 * Devices live in the arena given to config_load. A file without (endpoint ...) gets one default
 * endpoint, so `endpoint_count` is at least 1 after a successful load.
 */
struct config_t
{
	char		error[1024];		/**< why the last config_load() failed; "" otherwise */
	u32		endpoint_count;
	u32		tui_ms;			/**< (tui MS): live terminal UI of the context; 0 = off */
	/** @brief One (endpoint ...) section: the options the library takes, plus what a config adds. */
	struct config_endpoint_t
	{
		u32			line;		/**< line of the (endpoint ...) form, 0 if unknown */
		elk_endpoint_t	options;	/**< as elk_add_endpoint() takes them; strings in the persistent arena */
		fault_set_t		faults;		/**< (fault ...) in (endpoint ...): delay, drop, disconnect, corrupt at the endpoint */
	} endpoints[ENDPOINT_MAX_ENDPOINTS];
	u32		device_count;
	device_t*	devices[ENDPOINT_MAX_DEVICES];
	u32		device_lines[ENDPOINT_MAX_DEVICES];	/**< line of each (device ...) form, 0 if unknown */
	u32		defined_action_count;
	const char*	defined_actions[64];	/**< the text of each (define-action ...) form, in file order; strings in the persistent arena */
	u32		remote_count;
	/** @brief The (remote ...) forms in file order, strings in the persistent arena; actions name them by index (the first is `remote_base`). */
	elk_remote_t	remotes[REMOTE_MAX];
	u32		remote_base;		/**< remotes the context already had: the file's remotes follow them */
};

/**
 * @brief Reads Scheme config text (the bytes of a config file, NUL-terminated).
 *
 * - persistent: arena that keeps the devices (must outlive the config)
 * - scratch   : arena for temporary data; may be cleared afterwards
 * - source    : the file the text came from, or NULL for text in memory; it prefixes the message
 * - known     : the `known_count` names of the remotes a context already has, in index order
 *               (NULL when there are none): actions may name them too, and a (remote ...) of the
 *               text may not reuse a name. The text's remotes get the indices after them
 *               (config_t.remote_base).
 * - known_mqtt: bit i set when known remote i is an MQTT publisher (a gateway, remote-write or
 *               remote-read may not name it).
 * The text is read as data, never evaluated. On failure returns false and leaves a message a human
 * can act on in out->error. A message about a form starts with its position: `SOURCE:LINE: ` for
 * a file, `line LINE: ` for text in memory.
 */
bool	config_load(arena_t* persistent, arena_t* scratch, const char* text, const char* source,
		    const char (*known)[REMOTE_NAME_MAX], u32 known_count, u8 known_mqtt, config_t* out);

#endif
