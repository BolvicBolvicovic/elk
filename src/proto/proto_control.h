/**
 * @file
 * @brief Runtime control API behind the HTTP endpoint: `/api/...` reads and writes device
 *        tables and sets or clears faults while the server runs.
 *
 * Runs on the server thread inside net_poll(), so it needs no locking. JSON in and out, no
 * allocation. Opt-in with `(http (control on))`.
 */
#ifndef PROTO_CONTROL_H
#define PROTO_CONTROL_H

#include "net/net_obs.h"
#include "proto/proto_obs.h"

typedef struct proto_control_t proto_control_t;

/** @brief What the control API needs from its server; install with `obs.control.handler = proto_control_handle`. */
struct proto_control_t
{
	net_obs_t*	obs;		/**< remotes and request counters */
	const net_obs_modbus_t* modbus;	/**< the served devices */
	bool		tcp_like;	/**< transport has connections: the disconnect fault is valid */
	bool		mbap;		/**< transport frames have no checksum: corrupt checksum is invalid */
};

/**
 * @brief Serves one `/api/` request.
 *
 * @param user A proto_control_t.
 * @param method HTTP method, e.g. "GET".
 * @param path Path without the query, starting with `/api/`.
 * @param query Text after `?` (without it), or "".
 * @param body NUL-terminated request body, or "".
 * @param out Receives the JSON response body (NUL-terminated).
 * @param cap Size of @p out.
 * @param status Receives the HTTP status code.
 * @return Length of the JSON written to @p out.
 */
u32	proto_control_handle(void* user, const char* method, const char* path, const char* query,
			     const char* body, char* out, u32 cap, int* status);

#endif
