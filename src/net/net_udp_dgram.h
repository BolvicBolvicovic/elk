/**
 * @file
 * @brief Generic datagram medium: socket, read burst and delayed sending for a net_dgram_proto_t.
 *
 * Built on net_udp. It knows no protocol: each datagram read goes to the adapter's datagram(),
 * timers to its tick(), and the reply the adapter returns is sent when due.
 */
#ifndef NET_UDP_DGRAM_H
#define NET_UDP_DGRAM_H

#include "net/net_proto.h"
#include "net/net_udp.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct net_dgram_t net_dgram_t;
typedef struct net_obs_t net_obs_t;

/** @brief The medium: socket plus the adapter it serves; the caller keeps it at a stable address. */
struct net_dgram_t
{
	net_udp_t			udp;
	const net_dgram_proto_t*	proto;
	void*				actx;
	net_obs_t*			obs;	/**< wait and rejected-datagram counter; NULL = none */
};

/** @brief Prepares the medium (closed socket); no socket is opened. */
void	net_dgram_init(net_dgram_t* dgram, const net_dgram_proto_t* proto, void* actx, net_obs_t* obs);

/** @brief Binds the socket; 0, or -1 after a WARN. */
int	net_dgram_open(net_dgram_t* dgram, const char* bind_address, u16 port);

/** @brief True while the socket is open. */
bool	net_dgram_is_open(const net_dgram_t* dgram);

/**
 * @brief One wait-and-serve iteration, at most `max_wait_ms` (-1 = until the next deadline,
 *        1 s at most; 0 = nonblocking). Returns ELK_STEP_CONTINUE.
 */
s32	net_dgram_step(net_dgram_t* dgram, s32 max_wait_ms);

/** @brief Closes the socket and forgets delayed replies; idempotent. */
void	net_dgram_close(net_dgram_t* dgram);

#endif
