/**
 * @file
 * @brief Modbus RTU server over UDP datagrams.
 */
#ifndef RTU_UDP_SERVER_H
#define RTU_UDP_SERVER_H

#include "proto/proto_common.h"
#include "proto/udp_core.h"
#include "net/net_udp.h"
#include "net/net_udp_dgram.h"
#include "proto/rtu_framer.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct elk_device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct rtu_udp_server_t rtu_udp_server_t;

/**
 * @brief All state of one RTU-over-UDP server; the caller owns the storage and keeps it at a
 *        stable address between init and close.
 */
struct rtu_udp_server_t
{
	udp_core_t		core;		/**< first, see udp_core.h */
	rtu_framer_t			framer;	/**< scratch for the reply of one datagram */
};

/**
 * @brief Resets *server and binds the socket.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if it could not start.
 */
elk_result_t	rtu_udp_server_init(rtu_udp_server_t* server, const proto_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the next delayed response
 *        is due, at most 1 s; 0 = nonblocking).
 *
 * Returns ELK_STEP_CONTINUE, or ELK_STEP_DONE once rtu_udp_server_stop was called.
 */
s32	rtu_udp_server_step(rtu_udp_server_t* server, s32 max_wait_ms);

/** @brief Asks the server to stop; only sets a flag, so safe from a signal handler or thread. */
void	rtu_udp_server_stop(rtu_udp_server_t* server);

/**
 * @brief Closes the socket.
 *
 * Idempotent after init.
 */
void	rtu_udp_server_close(rtu_udp_server_t* server);

#endif
