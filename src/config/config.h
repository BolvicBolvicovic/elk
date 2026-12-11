/**
 * @file
 * @brief Config loader: the parsed (endpoint ...) section and the device list.
 */
#ifndef CONFIG_H
#define CONFIG_H

#include "build_config.h"
#include "vlib/c_types.h"
#include "vlib/arena.h"
#include "device/device.h"
#include "endpoint/endpoint.h"
#include "device/remote.h"
#include "os/os_serial.h"
#include <stdbool.h>

typedef struct config_t config_t;
typedef struct config_remote_t config_remote_t;
/** @brief One (endpoint ...) section; defined inside config_t. */
typedef struct config_endpoint_t config_endpoint_t;

#define CONFIG_DEFAULT_FRAME_GAP_MS	20	/**< fallback when baud is unknown and no explicit gap is set */
#define CONFIG_DEFAULT_TLS_PORT		802	/**< IANA mbap-s; plaintext TCP stays on 1502 */

/** @brief One (remote "NAME" ...): the PLC elk is the master of, with the client settings. */
struct config_remote_t
{
	char		name[REMOTE_NAME_MAX];
	elk_transport_t	transport;			/**< a client mode (util/transport.h TRANSPORT_CLIENT) */
	char		address[256];		/**< "" = 127.0.0.1 */
	u16		port;			/**< 0 is 802 with TLS */
	char		path[128];		/**< serial modes */
	u32		baud;
	u32		data_bits;
	parity_t	parity;
	u32		stop_bits;
	os_rs485_t	rs485;			/**< serial modes */
	u32		unit_id;		/**< default unit of the calls */
	u32		timeout_ms;
	u32		retries;
	u32		byte_timeout_ms;
	bool		tls;
	char		tls_ca_file[ENDPOINT_TLS_PATH_MAX];
	char		tls_cert_file[ENDPOINT_TLS_PATH_MAX];
	char		tls_key_file[ENDPOINT_TLS_PATH_MAX];
	char		tls_server_name[256];
	bool		tls_verify;
};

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
	/** @brief One (endpoint ...) section. */
	struct config_endpoint_t
	{
		u32		line;			/**< line of the (endpoint ...) form, 0 if unknown */
		char		id[ENDPOINT_ID_MAX];	/**< the id string right after (endpoint; lowercase letters, digits and '-' */
		elk_transport_t	transport;
		char		address[ENDPOINT_BIND_MAX];
		char		path[ENDPOINT_PATH_MAX];
		u16		port;
		u32		seed;			/**< seed for fault dice; 0 = fixed default */
		u32		idle_timeout_ms;	/**< close idle connections after N ms; 0 = disabled */
		u32		frame_gap_ms;		/**< RTU inter-frame silence override in ms; 0 = auto (baud-derived or default) */
		u32		baud;			/**< RTU serial baud rate; 0 = unknown */
		bool		strict_t15;		/**< RTU byte streams: opt-in t1.5 discard heuristic */
		bool		char_timing;		/**< RTU byte streams: character-level timing and line-rate replies */
		bool		broadcast_execute;	/**< RTU transports: execute unit-0 requests on all devices */
		u32		data_bits;		/**< ASCII byte streams: 7 or 8 */
		parity_t	parity;			/**< RTU and ASCII byte streams: serial parity */
		u32		stop_bits;		/**< RTU and ASCII byte streams: 1 or 2 */
		os_rs485_t	rs485;			/**< DEVICE modes: (rs485 off|kernel|rts), (rts-active low), (rts-delay-before-us N), (rts-delay-after-us N) */
		fault_set_t	faults;			/**< (fault ...) in (endpoint ...): delay, drop, disconnect, corrupt at the endpoint */
		bool		http_enabled;		/**< (http ...): health, readiness and metrics endpoint */
		u16		http_port;
		bool		http_control;		/**< (http (control on)): runtime control API under /api/ */
		bool		http_ui;		/**< (http (ui on)): web page on `/` (implies control) */
		char		http_allowed_hosts[256];	/**< (http (allowed-host "NAME")): comma-separated, at most 8 */
		char		http_address[ENDPOINT_BIND_MAX];
		bool		tls_enabled;		/**< tcp mode only: wrap MBAP in TLS */
		u32		tls_handshake_timeout_ms;	/**< TLS only: deadline from accept to handshake completion */
		char		tls_certificate[ENDPOINT_TLS_PATH_MAX];
		char		tls_private_key[ENDPOINT_TLS_PATH_MAX];
		char		tls_ca_certificate[ENDPOINT_TLS_PATH_MAX];
		bool		tls_require_client_certificate;
		elk_tls_version_t tls_min_version;
		char		tls1_2_ciphers[ENDPOINT_TLS_CIPHER_MAX];
		char		tls1_3_ciphersuites[ENDPOINT_TLS_CIPHER_MAX];
	} endpoints[ENDPOINT_MAX_ENDPOINTS];
	u32		device_count;
	device_t*	devices[ENDPOINT_MAX_DEVICES];
	u32		device_lines[ENDPOINT_MAX_DEVICES];	/**< line of each (device ...) form, 0 if unknown */
	u32		remote_count;
	config_remote_t	remotes[REMOTE_MAX];	/**< in file order; actions name them by index (the first is `remote_base`) */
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
