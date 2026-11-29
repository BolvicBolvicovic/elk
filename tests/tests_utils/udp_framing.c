#include "tests/tests_utils/udp_framing.h"
#include "modbus/ascii.h"
#include "modbus/mbap.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include <string.h>
#include <sys/socket.h>

/** True when nothing arrives within QUIET_MS (the buffer fits any framing). */
bool
udp_silent(int fd)
{
	u8 buf[MODBUS_ASCII_MAX_FRAME];

	return ts_udp_recv(fd, buf, sizeof(buf), QUIET_MS) < 0;
}

bool
mbap_udp_send(int fd, u8 unit, const u8* pdu, u32 pdu_len)
{
	return ts_mbap_send(fd, unit, ts_next_tid(), pdu, pdu_len);
}

/** One request/response; false when no valid reply arrives in time. */
bool
mbap_udp_exchange(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len)
{
	u16 tid = ts_next_tid();

	return ts_mbap_send(fd, unit, tid, req, req_len) &&
	       ts_udp_mbap_recv(fd, unit, tid, resp, resp_len, RECV_TIMEOUT_MS);
}

bool
rtu_udp_send(int fd, u8 addr, const u8* pdu, u32 pdu_len)
{
	u8  frame[MODBUS_RTU_MAX_FRAME];
	u32 len = modbus_rtu_encode(frame, addr, pdu, pdu_len);

	return len > 0 && send(fd, frame, len, 0) == (ssize_t)len;
}

/** One reply datagram that must be a valid RTU frame. */
bool
rtu_udp_recv(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	u8	  raw[MODBUS_RTU_MAX_FRAME + 16];
	const u8* body = NULL;
	s32	  got  = ts_udp_recv(fd, raw, sizeof(raw), timeout_ms);

	if (got < 4 ||
	    !modbus_rtu_decode(raw, (u32)got, addr, &body, pdu_len))
		return false;
	memcpy(pdu, body, *pdu_len);
	return true;
}

bool
rtu_udp_exchange(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len)
{
	u8 addr = 0;

	return rtu_udp_send(fd, unit, req, req_len) &&
	       rtu_udp_recv(fd, &addr, resp, resp_len, RECV_TIMEOUT_MS) &&
	       addr == unit;
}

bool
ascii_udp_send(int fd, u8 unit, const u8* pdu, u32 pdu_len)
{
	u8  frame[MODBUS_ASCII_MAX_FRAME];
	u32 n = modbus_ascii_encode(frame, unit, pdu, pdu_len);

	return n > 0 && send(fd, frame, n, 0) == (ssize_t)n;
}

/** One reply datagram must be exactly one complete frame. */
bool
ascii_udp_recv(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	u8	  raw[MODBUS_ASCII_MAX_FRAME];
	u8	  decoded[MODBUS_MAX_PDU + 2];
	const u8* p        = NULL;
	u32	  scan_len = 0;
	s32	  got      = ts_udp_recv(fd, raw, sizeof(raw), timeout_ms);

	if (got <= 0 ||
	    modbus_ascii_scan(raw, (u32)got, &scan_len) != MODBUS_ASCII_SCAN_FRAME ||
	    scan_len != (u32)got ||
	    !modbus_ascii_decode(raw, (u32)got, decoded, addr, &p, pdu_len))
		return false;
	memcpy(pdu, p, *pdu_len);
	return true;
}

bool
ascii_udp_exchange(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len)
{
	u8 addr = 0;

	return ascii_udp_send(fd, unit, req, req_len) &&
	       ascii_udp_recv(fd, &addr, resp, resp_len, RECV_TIMEOUT_MS) &&
	       addr == unit;
}
