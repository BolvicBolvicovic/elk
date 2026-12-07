/**
 * @file
 * @brief Generic TCP stream medium: connections, wait table and reply sending for a net_proto_t.
 *
 * Built on net_tcp_pool. It knows no protocol: bytes read go to the adapter's feed(), timers
 * to its tick(), and the adapter's queued reply is written when due.
 *
 * TLS is a feature of the medium (net_stream_set_tls): each accepted connection gets a session,
 * the medium drives the handshake (and its timeout), turns the session's want-read/want-write
 * into poll interest, and reads and writes through it. Plaintext that OpenSSL already decrypted
 * (SSL_pending) is fed to the adapter without waiting for the socket, but only while the
 * adapter is not busy, so a delayed reply or an upstream request is never overtaken. Without
 * net_stream_set_tls the path is plain recv/send.
 */
#ifndef NET_TCP_STREAM_H
#define NET_TCP_STREAM_H

#include "net/net_bind.h"
#include "net/net_proto.h"
#include "net/net_tls.h"
#include "net/net_tcp_pool.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct net_stream_conn_t net_stream_conn_t;
typedef struct net_stream_t net_stream_t;

/** @brief Limits of the stream medium. */
enum
{
	NET_STREAM_MAX_CONNECTIONS = 64,	/**< most connection slots a medium can drive */
	NET_STREAM_RECV_MAX	   = 2048,	/**< bytes read from a socket at once */
	NET_STREAM_REOPEN_RETRY_MS = 500,	/**< wait before the next try after a failed reopen */
};

/**
 * @brief First member of every stream adapter's connection struct: the neutral head, then the
 *        pool's slot part (the pool is handed `&conns->base`, `conn_size` apart).
 */
struct net_stream_conn_t
{
	net_conn_t	head;
	net_tcp_conn_t	base;
	net_tls_conn_t*	tls;		/**< NULL for plaintext connections; owned by the medium */
};

/** @brief The medium: pool plus the adapter it serves; the caller keeps it at a stable address. */
struct net_stream_t
{
	net_tcp_pool_t		pool;
	const net_proto_t*	proto;
	void*			actx;
	net_tls_ctx_t*		tls_ctx;		/**< NULL = plaintext only */
	u32			tls_handshake_timeout_ms; /**< close handshakes older than this; 0 = off */
	net_bind_t		bind;			/**< where the listener was opened, to reopen it after a restart fault */
};

/**
 * @brief Prepares the medium over caller-owned slots (`conn_size` bytes each, a net_stream_conn_t
 *        first); no socket is opened. At most NET_STREAM_MAX_CONNECTIONS slots are used.
 */
void	net_stream_init(net_stream_t* stream, const net_proto_t* proto, void* actx,
			net_stream_conn_t* conns, u32 conn_count, u32 conn_size, u32 idle_timeout_ms,
			net_obs_t* obs);

/**
 * @brief Wraps every connection accepted from now on in TLS through @p ctx (a context that was
 *        initialised successfully; the caller keeps it alive until net_stream_close()).
 *
 * @p handshake_timeout_ms is measured from accept and applies even when the idle timeout is off.
 */
void	net_stream_set_tls(net_stream_t* stream, net_tls_ctx_t* ctx, u32 handshake_timeout_ms);

/**
 * @brief Opens the listener; 0, or -1 when it cannot. The address is remembered for a restart
 *        fault (net_link.h): the stream closes the listener and every connection when one fires,
 *        reopens the listener at the same address once the link's down time has passed, and
 *        retries every NET_STREAM_REOPEN_RETRY_MS while that fails.
 */
int	net_stream_listen(net_stream_t* stream, const char* bind_address, u16 port);

/** @brief True while the listener is open. */
bool	net_stream_listening(const net_stream_t* stream);

/**
 * @brief One wait-and-serve iteration, at most `max_wait_ms` (-1 = until the next deadline,
 *        1 s at most; 0 = nonblocking). Returns ELK_STEP_CONTINUE.
 */
s32	net_stream_step(net_stream_t* stream, s32 max_wait_ms);

/** @brief Closes every connection (through the adapter's close()) and the listener; idempotent. */
void	net_stream_close(net_stream_t* stream);

#endif
