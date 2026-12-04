/**
 * @file
 * @brief Modbus RTU framing: CRC-16, frame encoding, decoding and boundary search.
 */
#include "modbus/rtu.h"
#include "modbus/pdu.h"
#include "modbus/mei_canopen.h"

/** @brief Reflected CRC-16/Modbus table (polynomial 0xA001). */
static const u16 crc16_table[256] = {
	0x0000, 0xC0C1, 0xC181, 0x0140, 0xC301, 0x03C0, 0x0280, 0xC241,
	0xC601, 0x06C0, 0x0780, 0xC741, 0x0500, 0xC5C1, 0xC481, 0x0440,
	0xCC01, 0x0CC0, 0x0D80, 0xCD41, 0x0F00, 0xCFC1, 0xCE81, 0x0E40,
	0x0A00, 0xCAC1, 0xCB81, 0x0B40, 0xC901, 0x09C0, 0x0880, 0xC841,
	0xD801, 0x18C0, 0x1980, 0xD941, 0x1B00, 0xDBC1, 0xDA81, 0x1A40,
	0x1E00, 0xDEC1, 0xDF81, 0x1F40, 0xDD01, 0x1DC0, 0x1C80, 0xDC41,
	0x1400, 0xD4C1, 0xD581, 0x1540, 0xD701, 0x17C0, 0x1680, 0xD641,
	0xD201, 0x12C0, 0x1380, 0xD341, 0x1100, 0xD1C1, 0xD081, 0x1040,
	0xF001, 0x30C0, 0x3180, 0xF141, 0x3300, 0xF3C1, 0xF281, 0x3240,
	0x3600, 0xF6C1, 0xF781, 0x3740, 0xF501, 0x35C0, 0x3480, 0xF441,
	0x3C00, 0xFCC1, 0xFD81, 0x3D40, 0xFF01, 0x3FC0, 0x3E80, 0xFE41,
	0xFA01, 0x3AC0, 0x3B80, 0xFB41, 0x3900, 0xF9C1, 0xF881, 0x3840,
	0x2800, 0xE8C1, 0xE981, 0x2940, 0xEB01, 0x2BC0, 0x2A80, 0xEA41,
	0xEE01, 0x2EC0, 0x2F80, 0xEF41, 0x2D00, 0xEDC1, 0xEC81, 0x2C40,
	0xE401, 0x24C0, 0x2580, 0xE541, 0x2700, 0xE7C1, 0xE681, 0x2640,
	0x2200, 0xE2C1, 0xE381, 0x2340, 0xE101, 0x21C0, 0x2080, 0xE041,
	0xA001, 0x60C0, 0x6180, 0xA141, 0x6300, 0xA3C1, 0xA281, 0x6240,
	0x6600, 0xA6C1, 0xA781, 0x6740, 0xA501, 0x65C0, 0x6480, 0xA441,
	0x6C00, 0xACC1, 0xAD81, 0x6D40, 0xAF01, 0x6FC0, 0x6E80, 0xAE41,
	0xAA01, 0x6AC0, 0x6B80, 0xAB41, 0x6900, 0xA9C1, 0xA881, 0x6840,
	0x7800, 0xB8C1, 0xB981, 0x7940, 0xBB01, 0x7BC0, 0x7A80, 0xBA41,
	0xBE01, 0x7EC0, 0x7F80, 0xBF41, 0x7D00, 0xBDC1, 0xBC81, 0x7C40,
	0xB401, 0x74C0, 0x7580, 0xB541, 0x7700, 0xB7C1, 0xB681, 0x7640,
	0x7200, 0xB2C1, 0xB381, 0x7340, 0xB101, 0x71C0, 0x7080, 0xB041,
	0x5000, 0x90C1, 0x9181, 0x5140, 0x9301, 0x53C0, 0x5280, 0x9241,
	0x9601, 0x56C0, 0x5780, 0x9741, 0x5500, 0x95C1, 0x9481, 0x5440,
	0x9C01, 0x5CC0, 0x5D80, 0x9D41, 0x5F00, 0x9FC1, 0x9E81, 0x5E40,
	0x5A00, 0x9AC1, 0x9B81, 0x5B40, 0x9901, 0x59C0, 0x5880, 0x9841,
	0x8801, 0x48C0, 0x4980, 0x8941, 0x4B00, 0x8BC1, 0x8A81, 0x4A40,
	0x4E00, 0x8EC1, 0x8F81, 0x4F40, 0x8D01, 0x4DC0, 0x4C80, 0x8C41,
	0x4400, 0x84C1, 0x8581, 0x4540, 0x8701, 0x47C0, 0x4680, 0x8641,
	0x8201, 0x42C0, 0x4380, 0x8341, 0x4100, 0x81C1, 0x8081, 0x4040,
};

u16
modbus_crc16(const u8* buf, u32 len)
{
	u16 crc = 0xFFFF;

	for (u32 i = 0; i < len; i++)
		crc = (u16)((crc >> 8) ^ crc16_table[(crc ^ buf[i]) & 0xFF]);

	return crc;
}

u32
modbus_rtu_encode(u8* buf, u8 addr, const u8* pdu, u32 pdu_len)
{
	u16 crc = 0;
	u32 len = 0;

	if (pdu_len > MODBUS_MAX_PDU)
		return 0;

	buf[0] = addr;
	for (u32 i = 0; i < pdu_len; i++)
		buf[1 + i] = pdu[i];

	len = 1 + pdu_len;
	crc = modbus_crc16(buf, len);
	buf[len] = (u8)(crc & 0xFF);
	buf[len + 1] = (u8)(crc >> 8);
	return len + 2;
}

bool
modbus_rtu_decode(const u8* buf, u32 len, u8* addr, const u8** pdu, u32* pdu_len)
{
	u16 crc = 0;
	u16 got = 0;

	if (len < 4 ||
	    len > MODBUS_RTU_MAX_FRAME)
		return false;

	crc = modbus_crc16(buf, len - 2);
	got = (u16)(buf[len - 2] | ((u16)buf[len - 1] << 8));
	if (crc != got)
		return false;

	*addr = buf[0];
	*pdu = buf + 1;
	*pdu_len = len - 3;
	return true;
}

bool
modbus_rtu_request_len(const u8* buf, u32 buf_len, u32* frame_len)
{
	u8	fc;
	u32	pdu_len = 0;

	if (buf_len < 2)
		return false;

	fc = buf[1];
	switch (fc)
	{
	case FC_READ_COILS:
	case FC_READ_DISCRETE_INPUTS:
	case FC_READ_HOLDING_REGISTERS:
	case FC_READ_INPUT_REGISTERS:
	case FC_WRITE_SINGLE_COIL:
	case FC_WRITE_SINGLE_REGISTER: { pdu_len = 5; } break;
	case FC_READ_EXCEPTION_STATUS:
	case FC_GET_COM_EVENT_COUNTER:
	case FC_GET_COM_EVENT_LOG:
	case FC_REPORT_SERVER_ID: { pdu_len = 1; } break;
	case FC_WRITE_MULTIPLE_COILS:
	case FC_WRITE_MULTIPLE_REGISTERS:
	{
		if (buf_len < 7)
			return false;
		pdu_len = 6 + (u32)buf[6];
	} break;
	case FC_MASK_WRITE_REGISTER: { pdu_len = 7; } break;
	case FC_READ_WRITE_MULTIPLE_REGISTERS:
	{
		/* addr + fc + read addr/qty + write addr/qty + byte count */
		if (buf_len < 11)
			return false;
		pdu_len = 10 + (u32)buf[10];
	} break;
	case FC_READ_FIFO_QUEUE: { pdu_len = 3; } break;
	case FC_READ_FILE_RECORD:
	case FC_WRITE_FILE_RECORD:
	{
		if (buf_len < 3)
			return false;
		pdu_len = 2 + (u32)buf[2];
	} break;
	case FC_ENCAPSULATED_INTERFACE_TRANSPORT:
	{
		if (buf_len < 3)
			return false;
		/* MEI 0x0E (device ID) is a fixed 4-byte PDU; MEI 0x0D (CANopen)
		 * carries a variable-length address/data field. */
		if (buf[2] == MEI_TYPE_READ_DEVICE_ID)
			pdu_len = 4;
		else if (!canopen_expected_pdu_len(buf + 1, buf_len - 1, &pdu_len))
			return false;
	} break;
	default: { return false; } break;
	}

	if (pdu_len < 1 ||
	    pdu_len > MODBUS_MAX_PDU)
		return false;

	*frame_len = 1 + pdu_len + 2;
	return true;
}

modbus_rtu_frame_result_t
modbus_rtu_next_frame(const u8* rx, u32 rx_len, u32* frame_len)
{
	u8		addr    = 0;
	const u8*	pdu     = NULL;
	u32		pdu_len = 0;
	u32		expected = 0;

	if (modbus_rtu_request_len(rx, rx_len, &expected))
	{
		if (expected <= rx_len &&
		    modbus_rtu_decode(rx, expected, &addr, &pdu, &pdu_len))
		{
			*frame_len = expected;
			return MODBUS_RTU_FRAME_FOUND;
		}
		if (expected > rx_len)
		{
			if (rx_len <= MODBUS_RTU_MAX_FRAME &&
			    modbus_rtu_decode(rx, rx_len, &addr, &pdu, &pdu_len))
			{
				*frame_len = rx_len;
				return MODBUS_RTU_FRAME_FOUND;
			}
			return MODBUS_RTU_FRAME_DISCARD;
		}
	}

	if (rx_len <= MODBUS_RTU_MAX_FRAME &&
	    modbus_rtu_decode(rx, rx_len, &addr, &pdu, &pdu_len))
	{
		*frame_len = rx_len;
		return MODBUS_RTU_FRAME_FOUND;
	}
	return MODBUS_RTU_FRAME_NONE;
}
