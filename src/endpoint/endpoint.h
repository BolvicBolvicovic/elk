/**
 * @file
 * @brief Transport-independent endpoint facade over every transport.
 */
#ifndef ENDPOINT_H
#define ENDPOINT_H

#include "mqtt/broker_server.h"
#include "proto/ascii_server.h"
#include "proto/ascii_udp_server.h"
#include "net/net_obs.h"
#include "net/net_tls.h"
#include "proto/proto_control.h"
#include "proto/proto_obs.h"
#include "proto/rtu_server.h"
#include "proto/rtu_udp_server.h"
#include "proto/tcp_server.h"
#include "proto/udp_server.h"
#include "device/fault.h"
#include "os/os_serial.h"
#include "util/health.h"
#include "util/transport.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct device_t device_t;
typedef struct endpoint_options_t endpoint_options_t;
typedef struct endpoint_t endpoint_t;

/**
 * @brief Limits and defaults shared by the config loader and the public API.
 */
enum
{
	ENDPOINT_MAX_DEVICES			= 16,
	ENDPOINT_MAX_ENDPOINTS			= 8,	/**< endpoints per config and per API context */
	ENDPOINT_ID_MAX				= ELK_MAX_NAME,	/**< longest endpoint name plus the NUL */
	ENDPOINT_DEFAULT_PORT			= 1502,
	ENDPOINT_DEFAULT_MQTT_PORT		= 1883,	/**< XPORT_MQTT without TLS */
	ENDPOINT_DEFAULT_MQTT_TLS_PORT		= 8883,	/**< XPORT_MQTT with TLS */
	ENDPOINT_DEFAULT_HTTP_PORT		= 9102,
	ENDPOINT_DEFAULT_IDLE_TIMEOUT_MS		= 0,
	ENDPOINT_DEFAULT_TLS_HANDSHAKE_TIMEOUT_MS	= 10000,
	ENDPOINT_DEFAULT_BAUD			= 0,	/**< 0 = unknown; derive RTU timing from tty when possible */
	ENDPOINT_BIND_MAX				= 128,
	ENDPOINT_PATH_MAX				= 256,
	ENDPOINT_TLS_PATH_MAX			= 256,
	ENDPOINT_TLS_CIPHER_MAX			= 512,
};

/**
 * @brief What to run, independent of any config file.
 *
 * Strings and devices are borrowed and must outlive the endpoint. Fields a transport does not use are
 * ignored (see the per-transport option structs in net).
 */
struct endpoint_options_t
{
	const char*	id;			/**< names the endpoint in logs and device assignments; NULL = none */
	transport_t	transport;			/**< any transport; the *_FD ones serve a host fd and a config cannot select them */
	const char*	address;		/**< TCP-family and UDP transports */
	u16		port;			/**< TCP-family and UDP transports */
	const char*	path;			/**< *_DEVICE transports */
	int		fd;			/**< *_FD transports: borrowed, never closed */
	u32		seed;
	u32		idle_timeout_ms;	/**< TCP-family transports; 0 = disabled */
	u32		frame_gap_ms;		/**< RTU transports; 0 = auto */
	u32		baud;			/**< RTU timing and serial line speed; 0 = unknown */
	bool		strict_t15;		/**< RTU byte streams */
	bool		char_timing;		/**< RTU byte streams: character-level timing and line-rate replies; needs baud */
	bool		broadcast_execute;	/**< RTU transports */
	u32		data_bits;		/**< ASCII serial transports: 7 or 8 (RTU always uses 8) */
	parity_t	parity;			/**< serial transports */
	u32		stop_bits;		/**< serial transports */
	os_rs485_t	rs485;			/**< DEVICE transports: RS-485 direction control */
	bool		mqtt_websocket;		/**< XPORT_MQTT: also take MQTT over WebSocket */
	const char*	mqtt_username;		/**< XPORT_MQTT: the login a client must give; NULL = anonymous */
	const char*	mqtt_password;		/**< XPORT_MQTT: its password; needs a user name; NULL = none */
	bool		tls_enabled;		/**< XPORT_TCP and XPORT_MQTT */
	u32		tls_handshake_timeout_ms;
	net_tls_config_t tls;
	const char*	http_address;	/**< HTTP health/metrics endpoint; NULL = off */
	u16		http_port;
	bool		http_control;		/**< serve the runtime control API under /api/ */
	bool		http_ui;		/**< serve the web page on `/`; implies http_control */
	const char*	http_allowed_hosts;	/**< extra Host names for /api/ and the page, comma-separated; NULL = none */
	const fault_set_t* faults;		/**< endpoint faults to set at start (delay, drop, disconnect, corrupt, restart only); NULL = none */
	device_t**	devices;
	u32		device_count;
	const health_sink_t* health_sink;	/**< where state changes go (see health.h); NULL = nowhere */
};

/**
 * @brief One running transport plus the serial fds the facade opened itself.
 *
 * Caller-owned, stable address between endpoint_init and endpoint_close.
 */
struct endpoint_t
{
	transport_t	transport;
	/** @brief The transport selected by `transport`; only that member is in use. */
	union
	{
		tcp_server_t		tcp;
		rtu_server_t		rtu;
		ascii_server_t		ascii;
		udp_server_t		udp;
		ascii_udp_server_t	ascii_udp;
		rtu_udp_server_t	rtu_udp;
		mqtt_broker_server_t	mqtt;
	};
	u32		mqtt_device_count;	/**< XPORT_MQTT: the device count the broker reads through a pointer */
	net_obs_t	obs;		/**< metrics, request logs and the HTTP endpoint */
	net_obs_modbus_t	modbus;	/**< the served devices and, for a Modbus transport, the counters attached to `obs` as its protocol section (an MQTT broker's section is its adapter) */
	proto_control_t	control;	/**< state behind `obs.control.handler` (the `/api/` handler) */
	char		id[ENDPOINT_ID_MAX];	/**< log prefix; "" = none */
	bool		done;		/**< a group step saw it finish (stopped, or its byte stream ended) */
	int		fd;		/**< opened by init in PTY/device modes, else -1 */
	int		slave_fd;	/**< PTY slave kept open, else -1 */
	char		pty_name[128];
	health_track_t	health;		/**< what endpoint_health() last saw */
};

/**
 * @brief Opens the PTY/serial device when the mode needs one, then starts the transport.
 *
 * Returns ELK_OK, ELK_ERR_SERIAL if the serial fd could not be opened/configured,
 * ELK_ERR_UNSUPPORTED for an fd mode on a platform without serial lines, ELK_ERR_INVALID for
 * character timing without a baud rate, or ELK_ERR_LISTEN if a TCP/UDP listener, the HTTP
 * endpoint or the TLS context could not be created. Nothing is left open on failure.
 */
/** @brief Bytes one endpoint slot takes in a context arena, for sizing a build. */
u32		endpoint_arena_bytes(void);

elk_result_t	endpoint_init(endpoint_t* endpoint, const endpoint_options_t* options);

/**
 * @brief The checks of endpoint_set_fault() for an endpoint of @p transport, without one.
 * @return NULL if it would accept the fault, else a static message.
 */
const char*	endpoint_check_fault(transport_t transport, fault_kind_t kind, const fault_t* fault);

/**
 * @brief Sets the endpoint fault of @p kind on an endpoint (the path of endpoint_init() and the API).
 *
 * Replaces the fault of that kind and restarts its schedule. Only delay, drop, disconnect,
 * corrupt (mode pdu) and restart (with `delay_ms` as the time down) are endpoint faults; disconnect needs a mode with connections.
 * @return NULL on success, else a static message.
 */
const char*	endpoint_set_fault(endpoint_t* endpoint, fault_kind_t kind, const fault_t* fault);

/** @brief Removes the endpoint fault of @p kind; false when the kind is not one of the endpoint kinds or not set. */
bool		endpoint_clear_fault(endpoint_t* endpoint, fault_kind_t kind);

/** @brief One poll iteration: a step_t value (util/step.h). */
s32	endpoint_step(endpoint_t* endpoint, s32 max_wait_ms);

/**
 * @brief First half of one frame of several endpoints with a single wait (see net_poll_group_t):
 *        resets @p group and records the wait of every live endpoint in it, without waiting.
 *
 * The caller may append its own entries, waits on the group, then calls endpoint_group_replay().
 *
 * @param endpoints Endpoints to step; NULL entries and endpoints that already finished are skipped.
 * @param count Number of entries in @p endpoints.
 * @param group Scratch for the shared wait, caller-owned.
 * @param max_wait_ms Longest wait the caller will take; negative = until the nearest deadline.
 * @return STEP_CONTINUE while some endpoint is live, STEP_DONE once every one has finished
 *         (or when there is none), STEP_ERROR if an endpoint failed.
 */
s32	endpoint_group_gather(endpoint_t** endpoints, u32 count, net_poll_group_t* group, s32 max_wait_ms);

/**
 * @brief Second half: after the wait, each endpoint steps again and reads the revents of its
 *        entries. Parameters and return values as endpoint_group_gather().
 */
s32	endpoint_group_replay(endpoint_t** endpoints, u32 count, net_poll_group_t* group);

/** @brief Asks the endpoint to stop; async-signal-safe, the next step returns STEP_DONE. */
void	endpoint_stop(endpoint_t* endpoint);

/**
 * @brief The state of the endpoint now, noted in its tracker: UP while it serves, DOWN while a
 *        restart fault holds it closed, STOPPED once it was stopped, STARTING before it served.
 *
 * @p detail (of @p cap bytes) receives why it is down or stopped, "" otherwise.
 */
elk_state_t	endpoint_health(endpoint_t* endpoint, u64 now_ms, char* detail, u32 cap);

/**
 * @brief Closes the transport and any fds endpoint_init opened.
 *
 * Idempotent after init.
 */
void	endpoint_close(endpoint_t* endpoint);

/**
 * @brief The port a TCP-family or UDP endpoint is bound to (what the OS picked for port 0, and what
 *        a restart fault reopens); 0 in the serial modes.
 */
u16	endpoint_port(const endpoint_t* endpoint);

/** @brief The port of the HTTP endpoint (what the OS picked for port 0); 0 when it is off. */
u16	endpoint_http_port(const endpoint_t* endpoint);

/** @brief PTY slave path in PTY modes, else NULL. */
const char*	endpoint_pty_name(const endpoint_t* endpoint);

/**
 * @brief Steps until stopped or the byte-stream peer goes away, then closes.
 *
 * Returns ELK_OK after a clean stop, ELK_ERR_IO on a poll error.
 */
elk_result_t	endpoint_serve(endpoint_t* endpoint);

/** @brief endpoint_init + endpoint_serve: the failure of either. */
elk_result_t	endpoint_run(endpoint_t* endpoint, const endpoint_options_t* options);

/**
 * @brief True when TLS is off or a TLS context can be created from the options (creates and
 *        destroys one in `tls`); otherwise tls->error says why.
 */
bool	endpoint_check_tls(const endpoint_options_t* options, net_tls_ctx_t* tls);

#endif
