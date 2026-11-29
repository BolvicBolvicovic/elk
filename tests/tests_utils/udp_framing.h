/** @file
 *  @brief Per-framing send/exchange helpers for the UDP test suites (MBAP, RTU, ASCII).
 *  Include after test_support.h. One datagram carries one frame; replies are checked strictly.
 */
#ifndef TESTS_TESTS_UTILS_UDP_FRAMING_H
#define TESTS_TESTS_UTILS_UDP_FRAMING_H

#include "tests/tests_utils/test_support.h"

#define RECV_TIMEOUT_MS	1000
#define QUIET_MS	200

/** True when nothing arrives within QUIET_MS (the buffer fits any framing). */
bool	udp_silent(int fd);
bool	mbap_udp_send(int fd, u8 unit, const u8* pdu, u32 pdu_len);
/** One request/response; false when no valid reply arrives in time. */
bool	mbap_udp_exchange(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len);
bool	rtu_udp_send(int fd, u8 addr, const u8* pdu, u32 pdu_len);
/** One reply datagram that must be a valid RTU frame. */
bool	rtu_udp_recv(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms);
bool	rtu_udp_exchange(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len);
bool	ascii_udp_send(int fd, u8 unit, const u8* pdu, u32 pdu_len);
/** One reply datagram must be exactly one complete frame. */
bool	ascii_udp_recv(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms);
bool	ascii_udp_exchange(int fd, u8 unit, const u8* req, u32 req_len, u8* resp, u32* resp_len);

#endif
