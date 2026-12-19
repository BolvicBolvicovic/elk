/**
 * @file
 * @brief Client framing: MBAP, RTU and ASCII request encoding and reply scanning.
 */
#include "client/client_framing.h"
#include "modbus/bytes.h"
#include "modbus/mbap.h"
#include "modbus/rtu.h"
#include "util/log.h"
#include <string.h>

/* Reply length of an RTU response whose first bytes are in buf: 1 known (*need), 0 need more
 * bytes to tell, -1 not derivable (user-defined or encapsulated function code). */
static int
rtu_reply_len(const u8* buf, u32 len, u32* need)
{
	u8 fc;

	if (len < 2)
		return 0;
	fc = buf[1];
	if (fc == (FC_ENCAPSULATED_INTERFACE_TRANSPORT | 0x80))
		return -1;	/* extended failure: a variable length after the code */
	if (fc & 0x80)
	{
		*need = 5;
		return 1;
	}
	switch (fc)
	{
	case FC_DIAGNOSTICS:
	{
		/* sub-function 0 echoes data of any length */
		if (len < 4)
			return 0;
		if (get_be16(buf + 2) == 0)
			return -1;
		*need = 8;
	} break;
	case FC_WRITE_SINGLE_COIL:
	case FC_WRITE_SINGLE_REGISTER:
	case FC_GET_COM_EVENT_COUNTER:
	case FC_WRITE_MULTIPLE_COILS:
	case FC_WRITE_MULTIPLE_REGISTERS: { *need = 8; } break;
	case FC_MASK_WRITE_REGISTER: { *need = 10; } break;
	case FC_READ_EXCEPTION_STATUS: { *need = 5; } break;
	case FC_READ_COILS:
	case FC_READ_DISCRETE_INPUTS:
	case FC_READ_HOLDING_REGISTERS:
	case FC_READ_INPUT_REGISTERS:
	case FC_GET_COM_EVENT_LOG:
	case FC_REPORT_SERVER_ID:
	case FC_READ_FILE_RECORD:
	case FC_WRITE_FILE_RECORD:
	case FC_READ_WRITE_MULTIPLE_REGISTERS:
	{
		if (len < 3)
			return 0;
		*need = 5u + buf[2];
	} break;
	case FC_READ_FIFO_QUEUE:
	{
		if (len < 4)
			return 0;
		*need = 6u + get_be16(buf + 2);
	} break;
	default: { return -1; } break;
	}
	return 1;
}

bool
client_framing_is_bus(const client_framing_t* f)
{
	return f->kind == ELK_FRAMING_MODBUS_RTU || f->kind == ELK_FRAMING_MODBUS_ASCII;
}

u32
client_framing_encode(client_framing_t* f, u8* out, u8 unit, const u8* req, u32 req_len)
{
	switch (f->kind)
	{
	case ELK_FRAMING_MODBUS_RTU: { return modbus_rtu_encode(out, unit, req, req_len); } break;
	case ELK_FRAMING_MODBUS_ASCII: { return modbus_ascii_encode(out, unit, req, req_len); } break;
	case ELK_FRAMING_MODBUS_MBAP:
	{
		mbap_header_t header = { .transaction = ++f->tid,
					 .length      = (u16)(req_len + 1),
					 .unit        = unit };

		mbap_encode(out, &header);
		memcpy(out + MBAP_HEADER_SIZE, req, req_len);
		return MBAP_HEADER_SIZE + req_len;
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
}

int
client_framing_parse(client_framing_t* f, bool datagram, const u8* rx, u32 len, u8 unit,
		     const u8** pdu, u32* pdu_len, u32* used)
{
	u8 addr = 0;

	switch (f->kind)
	{
	case ELK_FRAMING_MODBUS_RTU:
	{
		u32 need = len;
		int known = datagram ? 0 : rtu_reply_len(rx, len, &need);

		if (known == 0 && !datagram)
			return CLIENT_PARSE_MORE;
		if (known == 1 && len < need)
			return CLIENT_PARSE_MORE;
		if (!modbus_rtu_decode(rx, need, &addr, pdu, pdu_len))
			return known == 1 ? CLIENT_PARSE_BAD : CLIENT_PARSE_MORE;
		*used = need;
		return addr == unit ? CLIENT_PARSE_REPLY : CLIENT_PARSE_SKIP;
	} break;
	case ELK_FRAMING_MODBUS_ASCII:
	{
		u32 frame_len = 0;

		switch (modbus_ascii_scan(rx, len, &frame_len))
		{
		case MODBUS_ASCII_SCAN_NONE: { return CLIENT_PARSE_MORE; } break;
		case MODBUS_ASCII_SCAN_FRAME: { } break;
		default:
		{
			*used = frame_len;
			return CLIENT_PARSE_SKIP;
		} break;
		}
		*used = frame_len;
		if (!modbus_ascii_decode(rx, frame_len, f->decoded, &addr, pdu, pdu_len))
			return CLIENT_PARSE_BAD;
		return addr == unit ? CLIENT_PARSE_REPLY : CLIENT_PARSE_SKIP;
	} break;
	case ELK_FRAMING_MODBUS_MBAP:
	{
		mbap_header_t header;

		if (len < MBAP_HEADER_SIZE)
			return CLIENT_PARSE_MORE;
		mbap_decode(rx, &header);
		if (!mbap_is_valid(&header) ||
		    mbap_frame_size(&header) > MBAP_MAX_FRAME)
			return CLIENT_PARSE_BAD;
		if (len < mbap_frame_size(&header))
			return CLIENT_PARSE_MORE;
		*used    = mbap_frame_size(&header);
		*pdu     = rx + MBAP_HEADER_SIZE;
		*pdu_len = *used - MBAP_HEADER_SIZE;
		if (header.transaction != f->tid)
			return CLIENT_PARSE_SKIP;
		return header.unit == unit ? CLIENT_PARSE_REPLY : CLIENT_PARSE_BAD;
	} break;
	default: { INVALID_CODE_PATH; } break;
	}
}
