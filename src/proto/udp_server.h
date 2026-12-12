/**
 * @file
 * @brief Modbus UDP server.
 */
#ifndef UDP_SERVER_H
#define UDP_SERVER_H

#include "modbus/mbap.h"
#include "proto/proto_common.h"
#include "proto/udp_core.h"
#include "net/net_udp.h"
#include "net/net_udp_dgram.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct elk_device_t device_t;
typedef struct net_obs_t net_obs_t;
typedef struct udp_server_t udp_server_t;

/**
 * @brief All state of one Modbus UDP server (one MBAP ADU per datagram); the caller owns the
 *        storage and keeps it at a stable address between udp_server_init and udp_server_close.
 *
 * No process-global state.
 */
struct udp_server_t
{
	udp_core_t		core;		/**< first, see udp_core.h */
	u8			out[MBAP_MAX_FRAME];	/**< the reply the medium sends next */
};

/**
 * @brief Resets *server and binds the socket.
 *
 * Returns ELK_OK, or ELK_ERR_LISTEN if it could not start.
 */
elk_result_t	udp_server_init(udp_server_t* server, const proto_server_options_t* options);

/**
 * @brief One poll iteration, waiting at most max_wait_ms (-1 = until the next delayed response
 *        is due, at most 1 s; 0 = nonblocking).
 *
 * Returns ELK_STEP_CONTINUE, or ELK_STEP_DONE once udp_server_stop was called.
 */
s32	udp_server_step(udp_server_t* server, s32 max_wait_ms);

/** @brief Asks the server to stop; only sets a flag, so safe from a signal handler or thread. */
void	udp_server_stop(udp_server_t* server);

/**
 * @brief Closes the socket.
 *
 * Idempotent after init.
 */
void	udp_server_close(udp_server_t* server);

/**
 * @brief Init, step until stopped, close; no signal handlers are installed.
 *
 * Returns ELK_OK after a clean stop, the failure of the init, or ELK_ERR_IO if a wait failed.
 */
elk_result_t	udp_server_run(udp_server_t* server, const proto_server_options_t* options);

#endif
