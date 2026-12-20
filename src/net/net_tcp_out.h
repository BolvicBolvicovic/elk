/**
 * @file
 * @brief Generic outbound TCP stream medium: one connection to a server, kept up, driving a
 *        net_out_proto_t adapter.
 *
 * Where net_tcp_stream listens, this medium connects out (an MQTT publisher to its broker, ...).
 * It knows no protocol. The target is resolved once, in net_tcp_out_init() (which may block);
 * the step never blocks: the connect is nonblocking with a timeout, and a failed or lost
 * connection is retried with exponential backoff (reset by a connection that stayed up). The
 * adapter queues frames with net_tcp_out_send(); the queue is a fixed buffer in the struct, a
 * partial write is finished on later steps, and a frame that does not fit is refused.
 *
 * Endpoint link faults (net_link.h) are decided once per frame when it reaches the head of the
 * queue: delay holds it, drop discards it, corrupt flips a byte, disconnect closes the connection
 * (the queue is lost) and reconnects after the backoff, restart closes it and stays down for the
 * fault's `delay_ms` before connecting again.
 *
 * With `options->tls` the connection is TLS (a client session, the same net_tls layer as the client):
 * the handshake runs in the CONNECTING state, within a second connect timeout, and the adapter hears
 * `connected` only once it is done. Frames and received bytes are plaintext; the queue, the link
 * faults and the counters work as without TLS. The medium waits only through net_poll().
 */
#ifndef NET_TCP_OUT_H
#define NET_TCP_OUT_H

#include "net/net_bind.h"
#include "net/net_obs.h"
#include "net/net_proto.h"
#include "net/net_tls.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef enum net_out_state_t net_out_state_t;
typedef struct net_tcp_out_options_t net_tcp_out_options_t;
typedef struct net_tcp_out_t net_tcp_out_t;

/** @brief Limits and defaults of the outbound medium. */
enum
{
	NET_OUT_TX_MAX		= 4096,	/**< bytes the send queue holds */
	NET_OUT_FRAMES_MAX	= 16,	/**< frames the send queue holds */
	NET_OUT_RECV_MAX	= 2048,	/**< bytes read from the socket at once */
	NET_OUT_ADDR_MAX	= 4,	/**< addresses of the target kept; attempts rotate through them */
	NET_OUT_BACKOFF_MIN_MS	= 500,	/**< default first retry delay */
	NET_OUT_BACKOFF_MAX_MS	= 30000,/**< default retry delay cap */
	NET_OUT_CONNECT_MS	= 5000,	/**< default connect timeout */
	NET_OUT_STABLE_MS	= 10000,/**< default up time after which the backoff starts over */
	NET_OUT_TLS_NAME_MAX	= 256,	/**< longest name a TLS server certificate is checked against, with the NUL */
};

/** @brief Where the connection is. */
enum net_out_state_t
{
	NET_OUT_DOWN,		/**< no socket; the next attempt is due at `retry_at_ms` (and the link is up) */
	NET_OUT_CONNECTING,	/**< nonblocking connect (and, with TLS, the handshake) in progress */
	NET_OUT_UP,		/**< connected; the adapter was told */
};

/** @brief Timing of the outbound medium; a 0 field takes its default. */
struct net_tcp_out_options_t
{
	u32	backoff_min_ms;		/**< delay before the first retry, doubled per failure */
	u32	backoff_max_ms;		/**< cap of the retry delay */
	u32	connect_timeout_ms;	/**< a connect still pending after this has failed */
	u32	stable_ms;		/**< a connection up this long resets the backoff when it ends */
	const net_tls_client_config_t* tls;	/**< NULL = plain TCP; read by net_tcp_out_init() only */
	const char*	tls_name;		/**< name the server certificate must carry; NULL = the host */
};

/** @brief The medium: the caller keeps it at a stable address. */
struct net_tcp_out_t
{
	const net_out_proto_t*	proto;
	void*			actx;
	net_obs_t*		obs;
	net_tcp_out_options_t	opt;
	net_bind_t		target;			/**< host and port as given */
	char			peer[NET_BIND_HOST_MAX + 8];	/**< "host:port", for logs and the frame hook */
	os_addr_t		addrs[NET_OUT_ADDR_MAX];
	u32			addr_count;
	u32			addr_next;
	os_socket_t		fd;
	net_tls_ctx_t		tls_ctx;		/**< the client context; set up only with `opt.tls` */
	net_tls_conn_t*		tls;			/**< the session of this connection, NULL when none */
	bool			tls_on;			/**< the connection is TLS */
	bool			handshaking;		/**< CONNECTING: the TCP connect is done, the TLS handshake is not */
	bool			write_wants_read;	/**< the last TLS write waits for the peer, not for the socket */
	char			tls_name[NET_OUT_TLS_NAME_MAX];
	net_out_state_t		state;
	u64			retry_at_ms;
	u64			connect_deadline_ms;
	u64			up_since_ms;
	u32			backoff_ms;		/**< delay the next failure schedules */
	net_conn_t		head;			/**< link fault decision of the frame at the head of the queue */
	u32			frames;			/**< frames queued */
	u32			frame_len[NET_OUT_FRAMES_MAX];
	u32			tx_len;			/**< bytes queued */
	u32			head_sent;		/**< bytes of the head frame already written */
	u8			tx[NET_OUT_TX_MAX];
};

/**
 * @brief Prepares the medium and resolves @p host (an IP literal or a name; blocks as long as the
 *        resolver takes). No socket is opened: the first step connects.
 *
 * @p options may be NULL. @p obs may be NULL (no counters, hook or link faults); it must stay
 * valid until net_tcp_out_close(). Returns false, with a WARN, when the host does not resolve or
 * the TLS settings do not load (a CA, certificate or key file that cannot be read, a build
 * without TLS).
 */
bool	net_tcp_out_init(net_tcp_out_t* out, const net_out_proto_t* proto, void* actx,
			 const char* host, u16 port, const net_tcp_out_options_t* options,
			 net_obs_t* obs);

/**
 * @brief One wait-and-serve iteration, at most `max_wait_ms` (-1 = until the next deadline,
 *        1 s at most; 0 = nonblocking). Returns STEP_CONTINUE.
 */
s32	net_tcp_out_step(net_tcp_out_t* out, s32 max_wait_ms);

/**
 * @brief Queues one frame (shown to the frame hook first, which may rewrite or drop it).
 *
 * False when the connection is not up, or the queue has no room for it (the adapter decides
 * what that means); a frame the hook dropped counts as accepted. The bytes are copied.
 */
bool	net_tcp_out_send(net_tcp_out_t* out, const u8* data, u32 len);

/** @brief True when net_tcp_out_send() would take a frame of @p len bytes now (up, with room). */
bool	net_tcp_out_fits(const net_tcp_out_t* out, u32 len);

/** @brief Bytes queued and not yet written (the adapter may step until 0 before closing). */
u32	net_tcp_out_pending(const net_tcp_out_t* out);

/**
 * @brief The wait entry of the medium for a caller that waits itself (a wait hook): the socket
 *        with IN while up (plus OUT while frames are queued) and OUT while connecting; false
 *        when there is no socket (down).
 *
 * @p until_ms receives the medium's next deadline (retry, connect timeout, adapter timer or the
 * due time of the frame at the head of the queue), 0 when there is none; the caller waits until
 * then at the latest and steps the medium afterwards.
 */
bool	net_tcp_out_wait_entry(net_tcp_out_t* out, os_wait_entry_t* e, u64 now_ms, u64* until_ms);

/** @brief Closes the connection (the adapter hears disconnected()) and drops the queue; idempotent. */
void	net_tcp_out_close(net_tcp_out_t* out);

#endif
