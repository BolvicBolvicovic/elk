/**
 * @file
 * @brief Modbus function code numbers, shared by the layers that name them.
 */
#ifndef FUNCTION_CODE_H
#define FUNCTION_CODE_H

/** @brief Supported function codes. */
enum modbus_function_code
{
	FC_READ_COILS                     = 0x01,
	FC_READ_DISCRETE_INPUTS           = 0x02,
	FC_READ_HOLDING_REGISTERS         = 0x03,
	FC_READ_INPUT_REGISTERS           = 0x04,
	FC_WRITE_SINGLE_COIL              = 0x05,
	FC_WRITE_SINGLE_REGISTER          = 0x06,
	FC_READ_EXCEPTION_STATUS          = 0x07,
	FC_DIAGNOSTICS                    = 0x08,
	FC_GET_COM_EVENT_COUNTER          = 0x0B,
	FC_GET_COM_EVENT_LOG              = 0x0C,
	FC_WRITE_MULTIPLE_COILS           = 0x0F,
	FC_WRITE_MULTIPLE_REGISTERS       = 0x10,
	FC_REPORT_SERVER_ID               = 0x11,
	FC_READ_FILE_RECORD               = 0x14,
	FC_WRITE_FILE_RECORD              = 0x15,
	FC_MASK_WRITE_REGISTER            = 0x16,
	FC_READ_WRITE_MULTIPLE_REGISTERS  = 0x17,
	FC_READ_FIFO_QUEUE                = 0x18,
	FC_ENCAPSULATED_INTERFACE_TRANSPORT = 0x2B,
};

#endif
