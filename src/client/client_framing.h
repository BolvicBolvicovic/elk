/**
 * @file
 * @brief Client framing: how a Modbus request becomes bytes and how its reply is found in the bytes received.
 *
 * Pure functions on buffers: no connection, no clock, no descriptor. The client joins them to a
 * link (client/client_link.h) to make an exchange.
 */
#ifndef CLIENT_FRAMING_H
#define CLIENT_FRAMING_H

#include "elk.h"
#include "modbus/ascii.h"
#include "modbus/pdu.h"
#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct client_framing_t client_framing_t;

/** @brief Result of looking for the reply at the start of the receive buffer. */
enum
{
	CLIENT_PARSE_MORE  = 0,		/* incomplete */
	CLIENT_PARSE_REPLY = 1,		/* the reply to this request */
	CLIENT_PARSE_SKIP  = 2,		/* a frame that is not ours (stale, other unit): consume and go on */
	CLIENT_PARSE_BAD   = -1,	/* malformed */
};

/** @brief The largest frame of any framing: what a send or receive buffer must hold. */
enum
{
	CLIENT_FRAME_MAX = MODBUS_ASCII_MAX_FRAME,
};

/** @brief A framing and the little it remembers: the transaction id of MBAP and the scratch of ASCII decoding. */
struct client_framing_t
{
	elk_framing_t	kind;	/* MODBUS_MBAP, MODBUS_RTU or MODBUS_ASCII */
	u16		tid;	/* last transaction id used */
	u8		decoded[MODBUS_MAX_PDU + 2];
};

/** @brief True for the framings that address a unit on a bus (RTU, ASCII): unit 0 is a broadcast and units go to 247. */
bool	client_framing_is_bus(const client_framing_t* f);

/**
 * @brief Frames the request PDU for @p unit into @p out (CLIENT_FRAME_MAX bytes).
 * @return The frame length.
 */
u32	client_framing_encode(client_framing_t* f, u8* out, u8 unit, const u8* req, u32 req_len);

/**
 * @brief Looks for the reply to the last encoded request at the start of @p rx.
 * @param f The framing.
 * @param datagram The bytes are a datagram: one frame, never completed by later bytes.
 * @param rx Bytes received.
 * @param len Their count.
 * @param unit The unit the request went to.
 * @param pdu Receives the reply PDU (into @p rx or the framing's scratch) on CLIENT_PARSE_REPLY.
 * @param pdu_len Receives its length.
 * @param used Receives the frame length to consume on CLIENT_PARSE_REPLY and CLIENT_PARSE_SKIP.
 * @return CLIENT_PARSE_MORE, _REPLY, _SKIP or _BAD.
 */
int	client_framing_parse(client_framing_t* f, bool datagram, const u8* rx, u32 len, u8 unit,
			     const u8** pdu, u32* pdu_len, u32* used);

#endif
