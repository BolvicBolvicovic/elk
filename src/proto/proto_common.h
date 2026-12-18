/**
 * @file
 * @brief Helpers and types shared by the Modbus protocol adapters (pending replies, gateway forward slots, PDU and MBAP handling).
 */
#ifndef PROTO_COMMON_H
#define PROTO_COMMON_H

#include "elk.h"
#include "modbus/pdu.h"
#include "modbus/ascii.h"
#include "modbus/mbap.h"
#include "vlib/c_types.h"
#include <stdbool.h>
#include "vlib/macros.h"
#include "net/net_bind.h"
#include "proto/proto_obs.h"
#include "net/net_udp.h"
#include "os/os_serial.h"
#include "os/os_socket.h"
#include "net/net_tls.h"

typedef struct device_t device_t;
typedef enum proto_link_t proto_link_t;
typedef struct proto_server_options_t proto_server_options_t;
typedef struct rng_t rng_t;
typedef struct fault_decision_t fault_decision_t;
typedef struct net_obs_t net_obs_t;
typedef struct pending_response_t pending_response_t;
typedef struct net_forward_t net_forward_t;
typedef struct net_peer_forward_t net_peer_forward_t;
typedef struct net_forward_table_t net_forward_table_t;

/** @brief The byte-stream link a framing adapter runs on; it changes a few details of the adapter, never its framing. */
enum proto_link_t
{
	PROTO_LINK_SERIAL,	/**< one permanent line: a serial device, a PTY or a host fd */
	PROTO_LINK_TCP,		/**< TCP connections, many at once, each can be dropped by a disconnect fault */
};

/**
 * @brief What any Modbus server needs to run, whatever its transport: every `*_server_init()` takes this struct
 *        and reads the fields of its own transport.
 *
 * Devices and strings are borrowed, not copied. A field a transport does not use is ignored.
 * - TCP, RTU over TCP, ASCII over TCP, UDP, RTU over UDP, ASCII over UDP: `address`, `port`.
 * - TCP and the TCP-framed streams: `idle_timeout_ms` (0 = off); TLS (`tls_enabled`, `tls_handshake_timeout_ms`,
 *   `tls`) is for the plain Modbus TCP server only.
 * - RTU framing (RTU over TCP, RTU over UDP, serial RTU): `broadcast_execute` runs unit-0 requests on every
 *   device without a response; `frame_gap_ms` (0 = auto) and `baud` set the inter-frame silence of the stream forms.
 * - Serial lines (`rtu_server`, `ascii_server`): `fd` (borrowed, never closed), `baud`, `rs485` (only RS485_RTS is
 *   acted on here), `char_bits` (serial_char_bits(); with `baud` the air time of a reply under RS485_RTS) and,
 *   for RTU, `strict_t15` (discard partial frames on t1.5 gaps) and `char_timing` (character-level t1.5/t3.5 and
 *   line-rate replies; needs `baud`, supersedes `strict_t15`).
 */
struct proto_server_options_t
{
	proto_link_t	link;		/**< RTU and ASCII byte streams: the link they run on (the other servers have one) */
	const char*	address;
	u16		port;
	int		fd;
	u32		seed;
	u32		idle_timeout_ms;
	u32		frame_gap_ms;
	u32		baud;
	bool		strict_t15;
	bool		char_timing;
	bool		broadcast_execute;
	os_rs485_t	rs485;
	u32		char_bits;
	bool		tls_enabled;
	u32		tls_handshake_timeout_ms;
	net_tls_config_t tls;
	device_t**	devices;
	u32		device_count;
	net_obs_t*	obs;		/**< metrics, request logs, HTTP endpoint; NULL = none */
};

/**
 * @brief Shared delayed-response slot for byte-stream servers.
 *
 * ASCII frames are the larger wire format (hex-encoded PDU plus LRC and CRLF), so size for
 * ASCII; RTU frames fit as well.
 */
struct pending_response_t
{
	bool	active;
	u8	buf[MODBUS_ASCII_MAX_FRAME];
	u32	len;
	u32	sent;
	u64	due_ms;
};

/**
 * @brief One request of a gateway device waiting for its remote, owned by the connection or peer
 *        slot of a transport that supports forwarding.
 *
 * net_handle_pdu() and net_mbap_respond() start it (state WAITING, return 0), the context's
 * remotes complete it (DONE) while the server waits, and net_forward_finish() or
 * net_mbap_forward_finish() turn it into the reply. net_forward_cancel() abandons it. A transport
 * that holds no slot passes NULL and a gateway device answers it with exception 0x0A.
 */
struct net_forward_t
{
	remote_forward_t	fwd;
	device_t*		dev;
	u8			unit;		/**< unit id of the request */
	mbap_header_t		header;		/**< MBAP header of the request (MBAP transports) */
};

/** @brief Size of the forward table of a datagram server. */
enum
{
	NET_FORWARD_TABLE_SIZE	= 8,	/**< gateway requests of a datagram server waiting for their remote at once */
};

/** @brief A gateway request waiting for its remote, and the datagram peer its reply goes to. */
struct net_peer_forward_t
{
	net_forward_t	slot;
	net_udp_peer_t	peer;
};

/** @brief The forward slots of a datagram server (no connection to own them), each with its peer. */
struct net_forward_table_t
{
	net_peer_forward_t	entries[NET_FORWARD_TABLE_SIZE];
};

/**
 * @brief Returns a free slot of the table for the request of `peer` (remembering the peer), or,
 *        when all are in use, a busy one, which makes a gateway device answer 0x06 (see
 *        net_handle_pdu()).
 *
 * A caller that passes the slot to the request handler and finds it not idle afterwards has
 * started a forward; it is finished with net_forward_table_next_done() once DONE.
 */
net_forward_t*	net_forward_table_slot(net_forward_table_t* table, const net_udp_peer_t* peer);

/**
 * @brief Returns the next DONE forward at or after index *i (advancing *i past it) and its peer,
 *        or NULL when none is left; the caller finishes it, which frees the slot.
 */
net_forward_t*	net_forward_table_next_done(net_forward_table_t* table, u32* i, const net_udp_peer_t** peer);

/** @brief Abandons every waiting forward of the table (the server closes); idempotent. */
void		net_forward_table_cancel(net_forward_table_t* table);

/** @brief Sets *timeout_ms (a wait timeout) to 0 when a forward is DONE, so the server sends its reply now. */
void		net_forward_table_poll_timeout(const net_forward_table_t* table, int* timeout_ms);

/**
 * @brief Runs the PDU against the device, decides the response fault, and records and logs the
 *        request in `obs` (NULL records nothing).
 *
 * `peer` describes the client in logs (NULL for a byte stream); `unit` is the request's unit
 * id, which differs from the device's own for an any-unit device.
 *
 * A gateway device forwards the PDU through `slot` and returns 0 with the slot WAITING (nothing
 * is recorded until net_forward_finish()); when the remote's queue is full it answers 0x06 and
 * with a NULL `slot` 0x0A, at once. A `slot` that is not idle (the transport has no free one) is
 * answered 0x06 too.
 */
u32		net_handle_pdu(net_obs_t* obs, const char* peer, device_t* dev, u8 unit, rng_t* rng, u64 now_ms,
			       const u8* req, u32 req_len, u8* resp, fault_decision_t* decision,
			       net_forward_t* slot);

/**
 * @brief Turns a DONE slot into the response PDU (faults, observability) and frees the slot.
 *
 * Returns the PDU length like net_handle_pdu(); `decision` is the fault decision for it.
 */
u32		net_forward_finish(net_obs_t* obs, const char* peer, net_forward_t* slot, rng_t* rng, u64 now_ms,
				   u8* resp, fault_decision_t* decision);

/** @brief Abandons a slot that is waiting (its connection or server goes away); idempotent. */
void		net_forward_cancel(net_forward_t* slot);

/**
 * @brief Counts one bus communication error (FC 08 subfunction 0x000C) for every device on the
 *        bus.
 *
 * Used for bad frames on both RTU and ASCII byte streams.
 */
void		net_record_comm_error(net_obs_t* obs, device_t** devices, u32 count);

/** @brief Clears a queued response slot. */
void		pending_response_clear(pending_response_t* pending);

/**
 * @brief Drops a response that cannot be delivered after a hangup and stops the byte-stream
 *        server loop.
 */
bool		net_handle_hangup(pending_response_t* pending);

/**
 * @brief Handles one validated MBAP request (`request` = the PDU after the header) and writes
 *        the complete reply frame to `out` (MBAP_MAX_FRAME bytes): unknown units get exception 0x0B
 *        like every MBAP transport.
 *
 * Returns the frame length, or 0 when nothing is to be sent (no response, drop fault, the frame
 * hook dropped it, or a gateway device forwarded the request through `slot`, which is then
 * WAITING; the hook sees the finished frame). `peer` is for logs; `slot` may be NULL, see
 * net_handle_pdu().
 */
u32		net_mbap_respond(net_obs_t* obs, device_t** devices, u32 count, rng_t* rng, u64 now_ms,
				 const char* peer, const mbap_header_t* header,
				 const u8* request, u8* out, fault_decision_t* decision,
				 net_forward_t* slot);

/** @brief net_forward_finish() for an MBAP transport: writes the complete reply frame to `out` like net_mbap_respond(). */
u32		net_mbap_forward_finish(net_obs_t* obs, rng_t* rng, u64 now_ms, const char* peer,
					net_forward_t* slot, u8* out, fault_decision_t* decision);

#endif
