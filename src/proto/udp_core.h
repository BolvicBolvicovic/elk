/**
 * @file
 * @brief What the three Modbus-over-UDP servers (MBAP, RTU, ASCII) share: the options, the datagram
 *        medium, the gateway forward table, the dice and the stop flag, and the calls on them.
 */
#ifndef UDP_CORE_H
#define UDP_CORE_H

#include "proto/proto_common.h"
#include "net/net_udp_dgram.h"
#include "os/os_console.h"
#include "util/rng.h"
#include "vlib/c_types.h"

typedef struct udp_core_t udp_core_t;

/**
 * @brief The shared state of a UDP server; it is the first member of the server's struct, so the
 *        medium's callbacks (which get the server) can also be udp_core_deadline() and udp_core_reset().
 */
struct udp_core_t
{
	proto_server_options_t	options;
	net_dgram_t		dgram;
	net_forward_table_t	forwards;
	rng_t			rng;
	os_stop_flag_t		stop;
};

/**
 * @brief Prepares the medium for @p proto with @p actx (the server, whose first member is @p core) and binds the socket.
 *
 * @p listening is the start of the log line that says the server is ready (the address, the port and the
 * device count follow). Returns ELK_OK, or ELK_ERR_LISTEN if it could not bind.
 */
elk_result_t	udp_core_init(udp_core_t* core, const proto_server_options_t* options,
			      const net_dgram_proto_t* proto, void* actx, const char* listening);

/** @brief One poll iteration; ELK_STEP_DONE once udp_core_stop() was called. */
s32	udp_core_step(udp_core_t* core, s32 max_wait_ms);

/** @brief Asks the server to stop; only sets a flag, so safe from a signal handler or thread. */
void	udp_core_stop(udp_core_t* core);

/** @brief Closes the socket and abandons the gateway requests in flight; logs @p stopped when it was open. */
void	udp_core_close(udp_core_t* core, const char* stopped);

/** @brief The medium's deadline(): now while a gateway request has been answered, else 0. */
u64	udp_core_deadline(void* actx, u64 now_ms);

/** @brief The medium's reset(): the endpoint restarts, so the gateway requests in flight are abandoned. */
void	udp_core_reset(void* actx);

#endif
