/**
 * @file
 * @brief The server side of WebSocket (RFC 6455) as far as an MQTT broker needs it: the upgrade request
 *        and the frame headers. No state, no I/O.
 */
#ifndef WEBSOCKET_H
#define WEBSOCKET_H

#include "vlib/c_types.h"
#include <stdbool.h>

typedef struct websocket_frame_t websocket_frame_t;

/** @brief Frame opcodes and limits. */
enum
{
	WEBSOCKET_CONTINUATION	= 0x0,
	WEBSOCKET_TEXT		= 0x1,
	WEBSOCKET_BINARY	= 0x2,
	WEBSOCKET_CLOSE		= 0x8,
	WEBSOCKET_PING		= 0x9,
	WEBSOCKET_PONG		= 0xA,
	WEBSOCKET_HEADER_MAX	= 14,	/**< longest header: 2, an 8-byte length and the mask */
	WEBSOCKET_CONTROL_MAX	= 125,	/**< longest payload of a control frame */
	WEBSOCKET_RESPONSE_MAX	= 256,	/**< bytes that hold the answer to an upgrade request */
};

/** @brief A parsed frame header. */
struct websocket_frame_t
{
	bool	fin;
	bool	reserved;	/**< a reserved bit is set (no extension is offered: an error) */
	bool	masked;
	u8	opcode;
	u8	mask[4];
	u64	len;		/**< of the payload */
};

/**
 * @brief Reads the upgrade request at the start of @p request and builds the answer to it.
 *
 * The request must be a GET with `Upgrade: websocket`, `Sec-WebSocket-Version: 13` and a key. The
 * subprotocol `mqtt` is chosen when offered.
 *
 * @param used Receives the bytes of the request, the blank line included.
 * @param out Receives the `101 Switching Protocols` answer (at least WEBSOCKET_RESPONSE_MAX bytes).
 * @return The length of the answer; 0 while the request is incomplete; -1 when it is no such request.
 */
int	websocket_upgrade(const u8* request, u32 len, u32* used, char* out, u32 cap);

/** @brief Parses the header at the start of @p buf; returns its length, or 0 when more bytes are needed. */
u32	websocket_header_parse(const u8* buf, u32 len, websocket_frame_t* out);

/** @brief Writes the header of a whole, unmasked frame of @p len bytes (below 65536); returns its length (2 or 4). */
u32	websocket_header_build(u8* out, u8 opcode, u32 len);

#endif
