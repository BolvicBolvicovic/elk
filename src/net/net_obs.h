/**
 * @file
 * @brief Observability of one server: request metrics, structured request logs, and the
 *        HTTP health, readiness and Prometheus endpoint.
 *
 * Everything runs on the server's own thread: transports record into net_obs_t and poll the
 * endpoint's sockets together with their own through net_poll(). Nothing is allocated.
 */
#ifndef NET_OBS_H
#define NET_OBS_H

#include "net/net_close.h"
#include "net/net_link.h"
#include "os/os_mutex.h"
#include "os/os_socket.h"
#include "os/os_wait.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum net_frame_dir_t net_frame_dir_t;
typedef struct net_obs_t net_obs_t;
typedef enum net_poll_phase_t net_poll_phase_t;
typedef struct net_poll_group_t net_poll_group_t;
typedef struct net_wait_hook_t net_wait_hook_t;
typedef struct net_remote_stat_t net_remote_stat_t;
typedef struct net_endpoint_stat_t net_endpoint_stat_t;
/** @brief The remotes of an API context (src/api/remote.h), opaque to this layer. */
typedef struct remote_hub_t remote_hub_t;

/** @brief Limits of the metrics and HTTP endpoint. */
enum
{
	NET_OBS_LATENCY_BUCKETS	= 12,
	NET_OBS_HTTP_CONNS	= 4,	/**< concurrent HTTP clients; others wait in the backlog */
	NET_OBS_HTTP_IN		= 1024,	/**< request head limit */
	NET_OBS_HTTP_BODY	= 1024,	/**< request body limit (runtime control) */
	NET_OBS_HTTP_OUT	= 32768,/**< response limit, enough for 16 fully used devices */
	NET_OBS_HOST_MAX	= 128,	/**< longest bind address kept for the Host check */
	NET_OBS_HOSTS_MAX	= 256,	/**< allowed Host names, comma-separated, with the NUL */
	NET_OBS_HOSTS_COUNT	= 8,	/**< most allowed Host names */
	NET_OBS_HTTP_TIMEOUT_MS	= 2000,	/**< a connection must be done within this */
	NET_OBS_REMOTES_MAX	= 8,	/**< remotes shown by the metrics and the control API */
	NET_OBS_ENDPOINTS_MAX	= 16,	/**< endpoints shown by the metrics and the control API */
	NET_OBS_POLL_MAX	= 64,	/**< transport fds plus endpoint fds per wait */
	NET_OBS_GROUP_MAX	= 512,	/**< most entries one shared group wait takes (8 servers of 38 entries each fit) */
};

/** @brief Phase of a net_poll_group_t. */
enum net_poll_phase_t
{
	NET_POLL_GATHER,	/**< net_poll() only records the wait table and returns -1 */
	NET_POLL_REPLAY,	/**< net_poll() takes the results of the shared wait instead of waiting */
};

/**
 * @brief Lets several servers share one os_wait().
 *
 * A group step runs every server's step twice: in the gather phase each net_poll() appends its
 * entries here and returns -1 without waiting (so the step returns before doing any I/O), then one
 * os_wait() covers all entries, then in the replay phase each step runs again and net_poll()
 * hands it the revents of its own entries by fd. Steps do only time-based, idempotent work
 * (idle sweeps, due delayed responses) before polling, so running them twice is harmless.
 */
struct net_poll_group_t
{
	net_poll_phase_t phase;
	int		timeout_ms;	/**< shortest timeout a gathered step asked for; -1 = none */
	u32		count;
	os_wait_entry_t	entries[NET_OBS_GROUP_MAX];
	const net_obs_t* owner[NET_OBS_GROUP_MAX];	/**< server that appended each entry */
};

/** @brief Direction of a frame shown to the frame hook. */
enum net_frame_dir_t
{
	NET_FRAME_RECEIVED,
	NET_FRAME_SENT,
	NET_FRAME_DIRS,	/**< number of directions */
};

/**
 * @brief Renders the lines of a protocol section into the `/metrics` text with net_obs_put().
 *
 * @param section The `user` pointer of the section.
 * @param out Output buffer of the whole text.
 * @param size Size of @p out.
 * @param used Bytes of @p out used so far; advanced.
 */
typedef void (*net_section_fn)(const void* section, char* out, u32 size, u32* used);

/**
 * @brief Serves one `/api/` request for the host; the HTTP plumbing (Host and Origin checks, body
 *        limits, counters) stays in net_obs.
 *
 * @param user The `user` pointer stored next to the handler.
 * @param method HTTP method, e.g. "GET".
 * @param path Path without the query, starting with `/api/`.
 * @param query Text after `?` (without it), or "".
 * @param body NUL-terminated request body, or "".
 * @param out Receives the JSON response body (NUL-terminated).
 * @param cap Size of @p out.
 * @param status Receives the HTTP status code.
 * @return Length of the JSON written to @p out.
 */
typedef u32 (*net_control_fn)(void* user, const char* method, const char* path, const char* query,
			      const char* body, char* out, u32 cap, int* status);

/**
 * @brief Frame hook: sees one transport frame and may rewrite it in place.
 *
 * `data` holds `len` bytes and has room for `capacity`. Returns the new length (0 drops the
 * frame; above `capacity` it is dropped with a warning). `peer` is NULL on a byte stream.
 */
typedef u32 (*net_frame_fn)(void* user, net_frame_dir_t dir, const char* peer, u8* data, u32 len,
			    u32 capacity);

/**
 * @brief Connection hook: a client connection opened (`reason` NET_CLOSE_NONE) or closed.
 *
 * `id` is unique per server and never reused; `peer` is the log text of the client.
 */
typedef void (*net_conn_fn)(void* user, u64 id, const char* peer, net_close_reason_t reason);

/** @brief Upper bounds of the response latency histogram, in milliseconds. */
extern const u32 NET_OBS_LATENCY_MS[NET_OBS_LATENCY_BUCKETS];

/** @brief State of one remote (a PLC the context is the master of) for the metrics and the control API. */
struct net_remote_stat_t
{
	char	name[32];
	bool	ok;		/**< the last request got a reply */
	char	state[16];	/**< "starting", "up" or "down", as health_state_name() spells it */
	bool	replied;	/**< a reply has arrived at least once */
	u64	age_ms;		/**< since that reply */
	u64	sent;
	u64	answered;	/**< replies without an exception */
	u64	failed;
	u64	dropped;
	u32	queued;
	char	error[256];	/**< why the last request failed; "" otherwise */
};

/** @brief State of one endpoint of the context, for the metrics and the control API. */
struct net_endpoint_stat_t
{
	char	name[32];
	char	state[16];	/**< "starting", "up", "down" or "stopped", as health_state_name() spells it */
	u64	since_ms;	/**< in that state */
	u64	changes;	/**< state changes so far */
	char	detail[64];	/**< why it is down or stopped; "" otherwise */
};

/**
 * @brief Lets the host add descriptors to every wait of a server and run its own non-blocking
 *        work when the wait returns (the API uses it to step the remotes of a context), and
 *        reports the state of those remotes.
 *
 * Both functions run with the context lock held, so they must be cheap and idempotent. net_poll()
 * calls them only for a server waiting on its own: in a group (see net_poll_group_t) the host adds
 * that work to the shared wait itself. NULL functions do nothing.
 */
struct net_wait_hook_t
{
	remote_hub_t*	hub;
	/** @brief Appends at most `cap` entries to `out`, lowers `*timeout_ms` to its own next deadline; returns how many. */
	u32	(*gather)(remote_hub_t* hub, os_wait_entry_t* out, u32 cap, u64 now_ms, int* timeout_ms);
	/** @brief Runs after the wait returned (events or timeout). */
	void	(*ready)(remote_hub_t* hub, u64 now_ms);
	/** @brief Fills the state of the remotes for the metrics and the control API; returns how many. */
	u32	(*remotes)(remote_hub_t* hub, net_remote_stat_t* out, u32 cap, u64 now_ms);
	void*	host;		/**< passed to `endpoints`: the context, opaque to this layer */
	/** @brief Fills the state of every endpoint of the context for the metrics and the control API; returns how many. */
	u32	(*endpoints)(void* host, net_endpoint_stat_t* out, u32 cap, u64 now_ms);
};

/**
 * @brief Observability state of one server.
 *
 * Zero-initialized means "record nothing, serve nothing" until net_obs_init().
 */
struct net_obs_t
{
	const char*	transport;	/**< mode name for the text of log lines, e.g. "rtu-tcp" */
	const char*	link_name;	/**< the link, `link` label of the metrics and field of the JSON log, e.g. "tcp"; NULL = unknown */
	const char*	framing_name;	/**< the framing, `framing` label and field, e.g. "rtu"; NULL = unknown */
	u64		start_unix_s;	/**< wall-clock start, for elk_start_time_seconds */
	_Atomic bool	ready;		/**< serving; false before start and once stopping (stop may come from another thread) */
	os_mutex_t*	lock;		/**< context lock, released around the wait in net_poll(); NULL = none */
	net_poll_group_t* group;	/**< shared wait while a group step runs, else NULL */
	net_wait_hook_t	wait_hook;	/**< extra descriptors and work around the wait, set by the host after net_obs_init() */
	net_frame_fn	frame_fn;	/**< frame hook, or NULL; set by the host after net_obs_init() */
	void*		frame_user;
	net_conn_fn	conn_fn;	/**< connection hook, or NULL; set by the host after net_obs_init() */
	void*		conn_user;

	/** @brief Protocol-neutral counters exposed on `/metrics`. */
	struct net_metrics_t
	{
		u64	requests;		/**< decoded requests, whatever the protocol */
		u64	frames_rejected;	/**< malformed, bad checksum or oversized frames */
		u64	frames[NET_FRAME_DIRS];	/**< transport frames traced, by direction (sent: after the hook, dropped ones not counted) */
		u64	bytes[NET_FRAME_DIRS];	/**< bytes moved by the media, by direction (plaintext under TLS) */
		u64	latency_bucket[NET_OBS_LATENCY_BUCKETS];	/**< non-cumulative counts */
		u64	latency_count;
		u64	latency_sum_ms;
		u64	connections_total;
		u32	connections_active;
		u64	control_requests[2];	/**< runtime control requests: [0] ok, [1] error */
	} metrics;

	net_link_t	link;		/**< link faults of the server, set by the host (see net_link.h) */

	/** @brief Protocol section: counters of the protocol on top, opaque to this layer. */
	struct net_section_t
	{
		void*	user;		/**< passed to the render hooks; NULL = only the neutral metrics */
		net_section_fn	render_head;	/**< appends its lines after `elk_start_time_seconds`, or NULL */
		net_section_fn	render_tail;	/**< appends its lines after the control request counters, or NULL */
	} section;

	/** @brief Runtime control endpoint state. */
	struct net_control_t
	{
		net_control_fn handler;	/**< serves `/api/`, or NULL: `/api/` answers 404; set by the host after net_obs_init() */
		void*	user;		/**< first argument of `handler` */
		bool	ui;		/**< `GET /` serves the web page; set after net_obs_init() */
		/** HTTP bind address (the Host check accepts it unless it is a wildcard). */
		char	bind[NET_OBS_HOST_MAX];
		/** Extra Host names `/api/` and the page accept, comma-separated, case-insensitive. */
		char	allowed_hosts[NET_OBS_HOSTS_MAX];
	} control;

	/** @brief HTTP endpoint listener and its connections. */
	struct net_http_t
	{
		os_socket_t	listen_fd;	/**< OS_SOCKET_INVALID when the endpoint is off */
		/** @brief One HTTP client connection. */
		struct net_http_conn_t
		{
			os_socket_t	fd;	/**< OS_SOCKET_INVALID when the slot is free */
			u64	deadline_ms;
			u32	in_len;
			u32	out_size;
			u32	out_sent;	/**< bytes sent of `out` followed by `ext` */
			const u8* ext;		/**< static body sent after `out` (the web page), or NULL */
			u32	ext_len;
			u32	head_len;	/**< 0 until the request head is complete */
			u32	body_len;	/**< Content-Length */
			bool	writing;
			char	in[NET_OBS_HTTP_IN + NET_OBS_HTTP_BODY + 1];
			char	out[NET_OBS_HTTP_OUT];
		} conns[NET_OBS_HTTP_CONNS];
	} http;
};

/**
 * @brief Resets `obs` and, when `http_bind` is not NULL, opens the HTTP endpoint.
 *
 * @param obs Observability state to initialize.
 * @param transport Mode name used in logs and metrics; borrowed.
 * @param http_bind IPv4 or IPv6 literal for the endpoint, or NULL for no endpoint.
 * @param http_port Endpoint TCP port.
 * @return 0, or -1 if the endpoint could not listen (after a WARN).
 */
s32	net_obs_init(net_obs_t* obs, const char* transport, const char* http_bind, u16 http_port);

/**
 * @brief Checks a comma-separated Host name list for `http_allowed_hosts`.
 *
 * At most NET_OBS_HOSTS_COUNT names of letters, digits, `.`, `-` and `_`, in fewer than
 * NET_OBS_HOSTS_MAX characters in all. NULL and "" are valid (no names).
 */
bool	net_obs_hosts_valid(const char* list);

/** @brief Closes the endpoint and its connections. Idempotent; NULL is ignored. */
void	net_obs_close(net_obs_t* obs);

/**
 * @brief Counts one decoded request in the neutral counters.
 *
 * @param obs Observability state; NULL is ignored.
 * @param answered True if a response was produced (counts its latency).
 * @param latency_ms Scheduled response delay, in milliseconds (only used when @p answered).
 */
void	net_obs_count_request(net_obs_t* obs, bool answered, u32 latency_ms);

/**
 * @brief Shows a frame to the frame hook of @p obs, which may rewrite it in place.
 *
 * @param obs Observability state; NULL or no hook returns @p len unchanged.
 * @param dir Direction of the frame.
 * @param peer Client description for logs, or NULL for a byte stream.
 * @param data Frame bytes, with room for @p capacity.
 * @param len Frame length.
 * @param capacity Most bytes @p data can hold.
 * @return The (possibly new) length; 0 when the hook dropped the frame or returned more than
 *         @p capacity (WARN).
 */
u32	net_frame_trace(net_obs_t* obs, net_frame_dir_t dir, const char* peer, u8* data, u32 len,
			u32 capacity);

/**
 * @brief Copies a received frame into @p out (room for @p capacity, at least @p len) and shows it to
 *        the frame hook there, so the hook never overwrites bytes of the receive buffer.
 *
 * @return The length of the frame in @p out, 0 when dropped.
 */
u32	net_frame_rx(net_obs_t* obs, const char* peer, const u8* frame, u32 len, u8* out, u32 capacity);

/** @brief Adds @p n bytes moved in direction @p dir. NULL is ignored. */
void	net_obs_bytes(net_obs_t* obs, net_frame_dir_t dir, u32 n);

/** @brief Counts a frame that was rejected before reaching a device. NULL is ignored. */
void	net_obs_rejected(net_obs_t* obs);

/** @brief Counts an accepted (`opened` true) or closed client connection. NULL is ignored. */
void	net_obs_connection(net_obs_t* obs, bool opened);

/** @brief Appends formatted text to a bounded buffer; `*used` past `size` marks an overflow. */
void	net_obs_put(char* out, u32 size, u32* used, const char* fmt, ...)
	__attribute__((format(printf, 4, 5)));

/** @brief Escapes backslash, quote and newline of a Prometheus label value into @p out. */
void	net_obs_label_escape(char* out, u32 size, const char* text);

/**
 * @brief Renders the metrics in the Prometheus text exposition format (version 0.0.4).
 * @return Length written, or 0 if @p size is too small.
 */
u32	net_obs_render_metrics(const net_obs_t* obs, char* out, u32 size);

/**
 * @brief Handles the bytes in `conn->in` (`in_len`, as a socket read left them).
 *
 * Once the head and the Content-Length body are complete it builds the response into
 * `conn->out` and sets `writing`. Split from the socket code so a fuzzer can call it.
 * @return false if the connection must be closed (head too large).
 */
bool	net_obs_http_feed(net_obs_t* obs, struct net_http_conn_t* conn);

/**
 * @brief os_wait() for a transport: adds the endpoint's fds, waits, then serves the endpoint.
 *
 * `fds` and its revents are exactly as with os_wait(); the endpoint only lowers the timeout to
 * its own deadlines. `count` plus the endpoint's fds must fit NET_OBS_POLL_MAX.
 * In a group (see net_poll_group_t) the gather phase returns -1 and the replay phase the number
 * of ready entries.
 * @return os_wait()'s result for the whole set (negative on error).
 */
int	net_poll(net_obs_t* obs, os_wait_entry_t* fds, u32 count, int timeout_ms);

/**
 * @brief True if a transport's step should return STEP_DONE for its stop flag.
 *
 * In the replay phase of a group the wait already returned events for this server, so they are
 * served even when a stop arrived meanwhile (as a lone server does); the next gather ends it.
 * @param obs The server's observability state; may be NULL.
 * @param stop The transport's stop flag.
 */
bool	net_stop_requested(const net_obs_t* obs, bool stop);

/** @brief True while `obs` is in the gather phase, where net_poll() returns -1 without an error. */
bool	net_poll_gathering(const net_obs_t* obs);

#endif
