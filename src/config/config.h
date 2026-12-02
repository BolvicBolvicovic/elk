/**
 * @file
 * @brief Config loader: the parsed (server ...) section and the device list.
 */
#ifndef CONFIG_H
#define CONFIG_H

#include "build_config.h"
#include "vlib/c_types.h"
#include "vlib/arena.h"
#include "device/device.h"
#include "server/server.h"
#include "device/remote.h"
#include "os/os_serial.h"
#include <stdbool.h>

typedef enum config_tls_version_t config_tls_version_t;
typedef struct config_t config_t;
typedef enum config_remote_mode_t config_remote_mode_t;
typedef struct config_remote_t config_remote_t;
/** @brief One (server ...) section; defined inside config_t. */
typedef struct config_server_t config_server_t;

#define CONFIG_DEFAULT_FRAME_GAP_MS	20	/**< fallback when baud is unknown and no explicit gap is set */
#define CONFIG_DEFAULT_TLS_PORT		802	/**< IANA mbap-s; plaintext TCP stays on 1502 */

/** @brief Minimum TLS version accepted by a TLS-enabled TCP server. */
enum config_tls_version_t
{
	CONFIG_TLS_VERSION_1_2,
	CONFIG_TLS_VERSION_1_3,
};

/** @brief Framing and carrier of a (remote ...); the values match the client's modes. */
enum config_remote_mode_t
{
	CONFIG_REMOTE_TCP,
	CONFIG_REMOTE_UDP,
	CONFIG_REMOTE_RTU_TCP,
	CONFIG_REMOTE_RTU_UDP,
	CONFIG_REMOTE_ASCII_TCP,
	CONFIG_REMOTE_ASCII_UDP,
	CONFIG_REMOTE_RTU,
	CONFIG_REMOTE_ASCII,
};

/** @brief One (remote "NAME" ...): the PLC mogbus is the master of, with the client settings. */
struct config_remote_t
{
	char		name[REMOTE_NAME_MAX];
	config_remote_mode_t mode;
	char		host[256];		/**< "" = 127.0.0.1 */
	u16		port;			/**< 0 is 802 with TLS */
	char		path[128];		/**< serial modes */
	u32		baud;
	u32		data_bits;
	parity_t	parity;
	u32		stop_bits;
	u32		unit_id;		/**< default unit of the calls */
	u32		timeout_ms;
	u32		retries;
	u32		byte_timeout_ms;
	bool		tls;
	char		tls_ca_file[SERVER_TLS_PATH_MAX];
	char		tls_cert_file[SERVER_TLS_PATH_MAX];
	char		tls_key_file[SERVER_TLS_PATH_MAX];
	char		tls_server_name[256];
	bool		tls_verify;
};

/**
 * @brief Everything read from a config file.
 *
 * Devices live in the arena given to config_load. A file without (server ...) gets one default
 * server, so `server_count` is at least 1 after a successful load.
 */
struct config_t
{
	char		error[1024];		/**< why the last config_load() failed; "" otherwise */
	u32		server_count;
	/** @brief One (server ...) section. */
	struct config_server_t
	{
		char		id[SERVER_ID_MAX];	/**< (id "NAME"); "" = unnamed (only with a single server) */
		server_mode_t	mode;
		char		bind_address[SERVER_BIND_MAX];
		char		path[SERVER_PATH_MAX];
		u16		port;
		u32		seed;			/**< seed for fault dice; 0 = fixed default */
		u32		show_registers_ms;	/**< (show-registers MS): live register view; 0 = off */
		u32		idle_timeout_ms;	/**< close idle connections after N ms; 0 = disabled */
		u32		frame_gap_ms;		/**< RTU inter-frame silence override in ms; 0 = auto (baud-derived or default) */
		u32		baud;			/**< RTU serial baud rate; 0 = unknown */
		bool		strict_t15;		/**< RTU byte streams: opt-in t1.5 discard heuristic */
		bool		char_timing;		/**< RTU byte streams: character-level timing and line-rate replies */
		bool		broadcast_execute;	/**< RTU transports: execute unit-0 requests on all devices */
		u32		data_bits;		/**< ASCII byte streams: 7 or 8 */
		parity_t	parity;			/**< RTU and ASCII byte streams: serial parity */
		u32		stop_bits;		/**< RTU and ASCII byte streams: 1 or 2 */
		bool		http_enabled;		/**< (http ...): health, readiness and metrics endpoint */
		u16		http_port;
		bool		http_control;		/**< (http (control on)): runtime control API under /api/ */
		bool		http_ui;		/**< (http (ui on)): web page on `/` (implies control) */
		char		http_allowed_hosts[256];	/**< (http (allowed-host "NAME")): comma-separated, at most 8 */
		char		http_bind_address[SERVER_BIND_MAX];
		bool		tls_enabled;		/**< tcp mode only: wrap MBAP in TLS */
		u32		tls_handshake_timeout_ms;	/**< TLS only: deadline from accept to handshake completion */
		char		tls_certificate[SERVER_TLS_PATH_MAX];
		char		tls_private_key[SERVER_TLS_PATH_MAX];
		char		tls_ca_certificate[SERVER_TLS_PATH_MAX];
		bool		tls_require_client_certificate;
		config_tls_version_t tls_min_version;
		char		tls1_2_ciphers[SERVER_TLS_CIPHER_MAX];
		char		tls1_3_ciphersuites[SERVER_TLS_CIPHER_MAX];
	} servers[SERVER_MAX_SERVERS];
	u32		device_count;
	device_t*	devices[SERVER_MAX_DEVICES];
	u32		remote_count;
	config_remote_t	remotes[REMOTE_MAX];	/**< in file order; actions name them by index (the first is `remote_base`) */
	u32		remote_base;		/**< remotes the context already had: the file's remotes follow them */
};

/** @brief Maps a parity name to its enum value. */
bool		config_parity_from_name(const char* name, parity_t* out);

/**
 * @brief Reads a Scheme config file.
 *
 * - persistent: arena that keeps the devices (must outlive the config)
 * - scratch   : arena for temporary data; may be cleared afterwards
 * On failure returns false and leaves a message a human can act on in out->error.
 */
bool	config_load(arena_t* persistent, arena_t* scratch, const char* path, config_t* out);

/**
 * @brief config_load() for a context that already has remotes.
 *
 * `known` holds the `known_count` names of those remotes, in index order: actions may name them
 * too, and a (remote ...) of the file may not reuse a name. The file's remotes get the indices
 * after them (config_t.remote_base).
 */
bool	config_load_remotes(arena_t* persistent, arena_t* scratch, const char* path,
			    const char (*known)[REMOTE_NAME_MAX], u32 known_count, config_t* out);

/**
 * @brief Reads Scheme config text (not a file).
 *
 * Same as config_load(), with the text in memory; used by hosts that keep the config in a string
 * (the WebAssembly sandbox, an editor). `text` is NUL-terminated and read as data.
 */
bool	config_load_text(arena_t* persistent, arena_t* scratch, const char* text, config_t* out);

/**
 * @brief config_load_text() for a context that already has remotes; see config_load_remotes().
 */
bool	config_load_text_remotes(arena_t* persistent, arena_t* scratch, const char* text,
				 const char (*known)[REMOTE_NAME_MAX], u32 known_count, config_t* out);

/**
 * @brief Reads config text and adds its device forms to an existing device (see
 *        config_device_add_forms()).
 *
 * `text` is read as data, never evaluated. `known` holds the `known_count` names of the context's
 * remotes in index order, which actions of the forms may name. On failure returns false and leaves
 * the message in out->error; nothing else of `out` is used.
 */
bool	config_add_forms(arena_t* scratch, const char* text, const char (*known)[REMOTE_NAME_MAX],
			 u32 known_count, device_t* dev, config_t* out);

#endif
