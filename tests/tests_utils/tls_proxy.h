#ifndef TESTS_TLS_PROXY_H
#define TESTS_TLS_PROXY_H

#include "net/net_tls.h"
#include "vlib/c_types.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdbool.h>

/* A TLS front for a plain stub server (the MQTT stub broker): accepts TLS with tests/tls/server.pem
 * on its own port, connects to the target in plain and copies the bytes both ways, so the TLS paths
 * of the MQTT client and publisher are tested without a TLS broker. It serves one connection at a
 * time. Start it from `{ .fd = -1 }`. */

typedef struct tls_proxy_t tls_proxy_t;

struct tls_proxy_t
{
	int		fd;
	u16		port;
	u16		target;		/* the stub broker's port */
	pthread_t	thread;
	atomic_bool	stop;
	net_tls_ctx_t	tls;
};

bool	tls_proxy_start(tls_proxy_t* p, u16 target);
/* DEFER callback: stops the thread and closes the listener. */
void	tls_proxy_stop(void* arg);

#endif
