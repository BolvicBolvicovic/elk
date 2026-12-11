/**
 * @file
 * @brief Public C client API (include/elk.h, "Client"): function code encoding and reply
 *        checking over the client transport.
 */
#include "elk.h"
#include "util/rs485.h"
#include "client/client.h"
#include "modbus/bytes.h"
#include "modbus/mbap.h"
#include "modbus/mei_canopen.h"
#include "modbus/pdu.h"
#include "util/log.h"
#include "util/mqtt_wire.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

elk_client_options_t
elk_client_options_defaults(void)
{
	return (elk_client_options_t){
		.transport       = ELK_TRANSPORT_TCP,
		.address    = "127.0.0.1",
		.port       = 1502,
		.data_bits  = 8,
		.parity     = ELK_PARITY_NONE,
		.stop_bits  = 1,
		.timeout_ms = 1000,
		.tls_verify = true,
	};
}

elk_result_t
elk_client_open(const elk_client_options_t* options, elk_client_t** out)
{
	client_options_t o;

	*out = NULL;
	if (!options)
	{
		client_detached_errorf("options are required");
		return ELK_ERR_INVALID;
	}
	o.transport       = options->transport;
	o.address    = options->address;
	o.port       = options->port;
	o.path       = options->path;
	o.baud       = options->baud;
	o.data_bits  = options->data_bits;
	o.parity     = (parity_t)options->parity;
	o.stop_bits  = options->stop_bits;
	o.tls        = options->tls_enabled;
	o.timeout_ms = options->timeout_ms;
	o.retries    = options->retries;
	o.byte_timeout_ms = options->byte_timeout_ms;
	o.tls_ca_file     = options->tls_ca_file;
	o.tls_cert_file   = options->tls_cert_file;
	o.tls_key_file    = options->tls_key_file;
	o.tls_server_name = options->tls_server_name;
	o.tls_verify      = options->tls_verify;
	o.rs485           = rs485_from_public(&options->rs485);
	o.client_id       = options->client_id;
	return client_new(&o, out);
}

void
elk_client_close(elk_client_t* client)
{
	client_free(client);
}

const char*
elk_client_last_error(const elk_client_t* client)
{
	return client_error(client);
}

uint8_t
elk_client_last_exception(const elk_client_t* client)
{
	return client_exception(client);
}

elk_result_t
elk_client_connect(elk_client_t* client)
{
	return client_connect(client);
}

/* Sends req and leaves the whole reply PDU (function code first) in reply. */
static inline elk_result_t
call(elk_client_t* client, u8 unit, const u8* req, u32 req_len, u8* reply, u32* reply_len)
{
	return client_request(client, unit, req, req_len, reply, MODBUS_MAX_PDU, reply_len);
}

/* Records the message on the client and returns `code`, so callers can `return fail(...)`:
 * ELK_ERR_INVALID for a malformed or out-of-range call, ELK_ERR_FRAME for a reply that does
 * not match the request or does not fit the caller's buffer. */
static elk_result_t __attribute__((format(printf, 3, 4)))
fail(elk_client_t* client, elk_result_t code, const char* fmt, ...)
{
	char		text[128];
	va_list		ap;

	va_start(ap, fmt);
	vsnprintf(text, sizeof(text), fmt, ap);
	va_end(ap);
	client_set_error(client, "%s", text);
	return code;
}

#define BAD_REPLY	"reply to function code 0x%02X does not match the request"

elk_result_t
elk_client_request(elk_client_t* client, elk_request_t* request)
{
	u8		req[MODBUS_MAX_PDU];
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (request)
		request->reply_len = 0;
	if (!client ||
	    !request)
		return ELK_ERR_INVALID;
	if (request->function_code == 0 ||
	    request->function_code > 127 ||
	    request->data_len > sizeof(req) - 1 ||
	    (request->data_len && !request->data) ||
	    (request->reply_cap && !request->reply))
		return fail(client, ELK_ERR_INVALID, "a request needs a function code 1-127 and at most 252 data bytes");
	req[0] = request->function_code;
	if (request->data_len)
		memcpy(req + 1, request->data, request->data_len);
	err = call(client, request->unit, req, (u32)request->data_len + 1, pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len == 0)
		return ELK_OK;	/* broadcast */
	if (pdu_len - 1 > request->reply_cap)
		return fail(client, ELK_ERR_FRAME, "reply of %u data bytes does not fit the %zu-byte buffer",
				 pdu_len - 1, request->reply_cap);
	if (pdu_len > 1)
		memcpy(request->reply, pdu + 1, pdu_len - 1);
	request->reply_len = pdu_len - 1;
	return ELK_OK;
}

static elk_result_t
read_bits(elk_client_t* client, u8 fc, u8 unit, u16 address, u16 count, u8* values)
{
	u8		req[5] = { fc };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	u32		bytes   = ((u32)count + 7) / 8;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !values ||
	    count < 1 ||
	    count > MB_MAX_READ_BITS)
		return fail(client, ELK_ERR_INVALID, "read 1-%d bits from a unit other than 0 into a buffer", MB_MAX_READ_BITS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2 + bytes || pdu[1] != bytes)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, fc);
	for (u32 i = 0; i < count; i++)
		values[i] = (pdu[2 + i / 8] >> (i % 8)) & 1;
	return ELK_OK;
}

static elk_result_t
read_registers(elk_client_t* client, u8 fc, u8 unit, u16 address, u16 count, u16* values)
{
	u8		req[5] = { fc };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !values ||
	    count < 1 ||
	    count > MB_MAX_READ_REGISTERS)
		return fail(client, ELK_ERR_INVALID, "read 1-%d registers from a unit other than 0 into a buffer",
			      MB_MAX_READ_REGISTERS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2u + 2u * count || pdu[1] != 2 * count)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, fc);
	for (u32 i = 0; i < count; i++)
		values[i] = get_be16(pdu + 2 + 2 * i);
	return ELK_OK;
}

elk_result_t
elk_client_read_coils(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count, uint8_t* values)
{
	return read_bits(client, FC_READ_COILS, unit, address, count, values);
}

elk_result_t
elk_client_read_discrete_inputs(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
				   uint8_t* values)
{
	return read_bits(client, FC_READ_DISCRETE_INPUTS, unit, address, count, values);
}

elk_result_t
elk_client_read_holding_registers(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
				     uint16_t* values)
{
	return read_registers(client, FC_READ_HOLDING_REGISTERS, unit, address, count, values);
}

elk_result_t
elk_client_read_input_registers(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
				   uint16_t* values)
{
	return read_registers(client, FC_READ_INPUT_REGISTERS, unit, address, count, values);
}

/* FC 05, 06, 15, 16, 21 and 22 echo the first echo_len request bytes. */
static elk_result_t
write_echo(elk_client_t* client, u8 unit, const u8* req, u32 req_len, u32 echo_len)
{
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	err = call(client, unit, req, req_len, pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 0 && (pdu_len != echo_len || memcmp(pdu, req, echo_len) != 0))
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	return ELK_OK;
}

elk_result_t
elk_client_write_coil(elk_client_t* client, uint8_t unit, uint16_t address, bool on)
{
	u8 req[5] = { FC_WRITE_SINGLE_COIL };

	put_be16(req + 1, address);
	put_be16(req + 3, on ? 0xFF00 : 0x0000);
	return write_echo(client, unit, req, sizeof(req), sizeof(req));
}

elk_result_t
elk_client_write_register(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t value)
{
	u8 req[5] = { FC_WRITE_SINGLE_REGISTER };

	put_be16(req + 1, address);
	put_be16(req + 3, value);
	return write_echo(client, unit, req, sizeof(req), sizeof(req));
}

elk_result_t
elk_client_mask_write_register(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t and_mask,
				  uint16_t or_mask)
{
	u8 req[7] = { FC_MASK_WRITE_REGISTER };

	put_be16(req + 1, address);
	put_be16(req + 3, and_mask);
	put_be16(req + 5, or_mask);
	return write_echo(client, unit, req, sizeof(req), sizeof(req));
}

elk_result_t
elk_client_write_coils(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
			  const uint8_t* values)
{
	u8	req[6 + (MB_MAX_WRITE_BITS + 7) / 8] = { FC_WRITE_MULTIPLE_COILS };
	u32	bytes = ((u32)count + 7) / 8;

	if (!client)
		return ELK_ERR_INVALID;
	if (!values ||
	    count < 1 ||
	    count > MB_MAX_WRITE_BITS)
		return fail(client, ELK_ERR_INVALID, "write 1-%d coils from a buffer", MB_MAX_WRITE_BITS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	req[5] = (u8)bytes;
	for (u32 i = 0; i < count; i++)
		if (values[i])
			req[6 + i / 8] |= (u8)(1u << (i % 8));
	return write_echo(client, unit, req, 6 + bytes, 5);
}

elk_result_t
elk_client_write_registers(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
			      const uint16_t* values)
{
	u8 req[6 + 2 * MB_MAX_WRITE_REGISTERS] = { FC_WRITE_MULTIPLE_REGISTERS };

	if (!client)
		return ELK_ERR_INVALID;
	if (!values ||
	    count < 1 ||
	    count > MB_MAX_WRITE_REGISTERS)
		return fail(client, ELK_ERR_INVALID, "write 1-%d registers from a buffer", MB_MAX_WRITE_REGISTERS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	req[5] = (u8)(2 * count);
	for (u32 i = 0; i < count; i++)
		put_be16(req + 6 + 2 * i, values[i]);
	return write_echo(client, unit, req, 6 + 2u * count, 5);
}

elk_result_t
elk_client_read_write_registers(elk_client_t* client, uint8_t unit, uint16_t read_address,
				   uint16_t read_count, uint16_t* read_values, uint16_t write_address,
				   uint16_t write_count, const uint16_t* write_values)
{
	u8		req[10 + 2 * 121] = { FC_READ_WRITE_MULTIPLE_REGISTERS };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !read_values ||
	    !write_values ||
	    read_count < 1 ||
	    read_count > MB_MAX_READ_REGISTERS ||
	    write_count < 1 ||
	    write_count > 121)
		return fail(client, ELK_ERR_INVALID, "read 1-%d and write 1-121 registers, from a unit other than 0, with buffers",
			      MB_MAX_READ_REGISTERS);
	put_be16(req + 1, read_address);
	put_be16(req + 3, read_count);
	put_be16(req + 5, write_address);
	put_be16(req + 7, write_count);
	req[9] = (u8)(2 * write_count);
	for (u32 i = 0; i < write_count; i++)
		put_be16(req + 10 + 2 * i, write_values[i]);
	err = call(client, unit, req, 10 + 2u * write_count, pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2u + 2u * read_count || pdu[1] != 2 * read_count)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	for (u32 i = 0; i < read_count; i++)
		read_values[i] = get_be16(pdu + 2 + 2 * i);
	return ELK_OK;
}

/* Walks `count` [id][length][value] objects at p; returns the bytes they take, or 0 when they do
 * not fit in `avail`; *last_id is the id of the last one. */
static u32
walk_objects(const u8* p, u32 avail, u32 count, u8* last_id)
{
	u32 used = 0;

	for (u32 i = 0; i < count; i++)
	{
		if (used + 2 > avail || used + 2 + p[used + 1] > avail)
			return 0;
		*last_id = p[used];
		used += 2u + p[used + 1];
	}
	return used;
}

elk_result_t
elk_client_read_device_identification(elk_client_t* client, uint8_t unit, uint8_t read_code,
					 uint8_t object_id, uint8_t* out, size_t cap, size_t* out_len,
					 uint8_t* conformity)
{
	size_t		total = 0;
	u8		level = 0;
	u8		next  = object_id;

	if (out_len)
		*out_len = 0;
	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !out_len ||
	    (cap && !out) ||
	    read_code < 1 ||
	    read_code > 4)
		return fail(client, ELK_ERR_INVALID, "read the device identification (code 1-4) from a unit other than 0 with a length");

	/* Every round returns at least one object and there are at most 256. */
	for (u32 round = 0; round < 256; round++)
	{
		u8		req[4] = { FC_ENCAPSULATED_INTERFACE_TRANSPORT, MEI_TYPE_READ_DEVICE_ID, read_code, next };
		u8		pdu[MODBUS_MAX_PDU];
		u32		pdu_len = 0;
		u8		last_id = 0;
		u32		used;
		elk_result_t	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);

		if (err != ELK_OK)
			return err;
		/* [2B][0E][code][conformity][more][next object][count] then the objects */
		if (pdu_len < 7 ||
		    pdu[1] != MEI_TYPE_READ_DEVICE_ID ||
		    pdu[2] != read_code ||
		    (pdu[4] != 0x00 && pdu[4] != 0xFF) ||
		    pdu[6] == 0)
			return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
		used = walk_objects(pdu + 7, pdu_len - 7, pdu[6], &last_id);
		if (used == 0 ||
		    used != pdu_len - 7 ||
		    (pdu[4] == 0xFF && (read_code == 4 || pdu[5] <= last_id)))
			return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
		if (total + used > cap)
			return fail(client, ELK_ERR_FRAME,
				    "the identification objects (%zu bytes) do not fit the %zu-byte buffer", total + used, cap);
		memcpy(out + total, pdu + 7, used);
		total += used;
		level  = pdu[3];
		if (pdu[4] == 0x00)
		{
			*out_len = total;
			if (conformity)
				*conformity = level;
			return ELK_OK;
		}
		next = pdu[5];
	}
	return fail(client, ELK_ERR_FRAME, BAD_REPLY, FC_ENCAPSULATED_INTERFACE_TRANSPORT);
}

elk_result_t
elk_client_read_exception_status(elk_client_t* client, uint8_t unit, uint8_t* status)
{
	static const u8	req[] = { FC_READ_EXCEPTION_STATUS };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 || !status)
		return fail(client, ELK_ERR_INVALID, "read the exception status of a unit other than 0 into a buffer");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	*status = pdu[1];
	return ELK_OK;
}

elk_result_t
elk_client_diagnostics(elk_client_t* client, uint8_t unit, uint16_t sub_function, const uint8_t* data,
			  size_t data_len, uint8_t* out, size_t cap, size_t* out_len)
{
	u8		req[MODBUS_MAX_PDU] = { FC_DIAGNOSTICS };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (out_len)
		*out_len = 0;
	if (!client)
		return ELK_ERR_INVALID;
	if (!out_len ||
	    (cap && !out) ||
	    data_len > sizeof(req) - 3 ||
	    (data_len && !data))
		return fail(client, ELK_ERR_INVALID, "send at most %zu data bytes with a reply length", sizeof(req) - 3);
	put_be16(req + 1, sub_function);
	if (data_len)
		memcpy(req + 3, data, data_len);
	err = call(client, unit, req, 3 + (u32)data_len, pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len == 0)
		return ELK_OK;	/* broadcast */
	if (pdu_len < 3 ||
	    get_be16(pdu + 1) != sub_function ||
	    (sub_function != 0 && pdu_len != 5))
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu_len - 3 > cap)
		return fail(client, ELK_ERR_FRAME, "reply of %u data bytes does not fit the %zu-byte buffer", pdu_len - 3, cap);
	if (pdu_len > 3)
		memcpy(out, pdu + 3, pdu_len - 3);
	*out_len = pdu_len - 3;
	return ELK_OK;
}

elk_result_t
elk_client_get_comm_event_counter(elk_client_t* client, uint8_t unit, uint16_t* status,
				     uint16_t* event_count)
{
	static const u8	req[] = { FC_GET_COM_EVENT_COUNTER };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !status ||
	    !event_count)
		return fail(client, ELK_ERR_INVALID, "read the event counter of a unit other than 0 into buffers");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 5)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	*status      = get_be16(pdu + 1);
	*event_count = get_be16(pdu + 3);
	return ELK_OK;
}

elk_result_t
elk_client_get_comm_event_log(elk_client_t* client, uint8_t unit, uint16_t* status,
				 uint16_t* event_count, uint16_t* message_count, uint8_t* events,
				 size_t cap, size_t* events_len)
{
	static const u8	req[] = { FC_GET_COM_EVENT_LOG };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (events_len)
		*events_len = 0;
	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !status ||
	    !event_count ||
	    !message_count ||
	    !events_len ||
	    (cap && !events))
		return fail(client, ELK_ERR_INVALID, "read the event log of a unit other than 0 into buffers");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	/* [0C][byte count][status 2][events 2][messages 2][event bytes, at most 64] */
	if (pdu_len < 8 ||
	    pdu[1] < 6 ||
	    pdu[1] > 6 + 64 ||
	    pdu_len != 2u + pdu[1])
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu[1] - 6u > cap)
		return fail(client, ELK_ERR_FRAME, "the event log (%u bytes) does not fit the %zu-byte buffer", pdu[1] - 6u, cap);
	*status        = get_be16(pdu + 2);
	*event_count   = get_be16(pdu + 4);
	*message_count = get_be16(pdu + 6);
	if (pdu[1] > 6)
		memcpy(events, pdu + 8, pdu[1] - 6u);
	*events_len = pdu[1] - 6u;
	return ELK_OK;
}

elk_result_t
elk_client_report_server_id(elk_client_t* client, uint8_t unit, uint8_t* out, size_t cap, size_t* out_len)
{
	static const u8	req[] = { FC_REPORT_SERVER_ID };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (out_len)
		*out_len = 0;
	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !out_len ||
	    (cap && !out))
		return fail(client, ELK_ERR_INVALID, "read the server id of a unit other than 0 with a length");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len < 2 || pdu_len != 2u + pdu[1])
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu[1] > cap)
		return fail(client, ELK_ERR_FRAME, "the server id report (%u bytes) does not fit the %zu-byte buffer", pdu[1], cap);
	if (pdu[1])
		memcpy(out, pdu + 2, pdu[1]);
	*out_len = pdu[1];
	return ELK_OK;
}

/* One sub-request of FC 14/15 must name a record range that exists in the protocol. */
static inline bool
file_record_valid(const elk_client_file_record_t* r)
{
	return r->file >= 1 &&
	       r->length >= 1 &&
	       (u32)r->record + r->length - 1 <= 9999 &&
	       r->values;
}

elk_result_t
elk_client_read_file_records(elk_client_t* client, uint8_t unit, const elk_client_file_record_t* records,
				size_t count)
{
	u8		req[2 + 7 * 35] = { FC_READ_FILE_RECORD };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	u32		used = 2;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !records ||
	    count < 1 ||
	    count > 35)
		return fail(client, ELK_ERR_INVALID, "read 1-35 file records from a unit other than 0");
	for (size_t i = 0; i < count; i++)
	{
		if (!file_record_valid(&records[i]))
			return fail(client, ELK_ERR_INVALID, "file record %zu: file 1-65535, records 0-9999, length 1 or more, a buffer", i);
		req[used] = FILE_RECORD_REFERENCE;
		put_be16(req + used + 1, records[i].file);
		put_be16(req + used + 3, records[i].record);
		put_be16(req + used + 5, records[i].length);
		used += 7;
	}
	req[1] = (u8)(used - 2);
	err = call(client, unit, req, used, pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	/* [14][data length] then per sub-request [1 + 2 x length][06][values] */
	if (pdu_len < 2 || pdu_len != 2u + pdu[1])
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	used = 2;
	for (size_t i = 0; i < count; i++)
	{
		u32 bytes = 2u * records[i].length;

		if (used + 2 + bytes > pdu_len ||
		    pdu[used] != 1 + bytes ||
		    pdu[used + 1] != FILE_RECORD_REFERENCE)
			return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
		for (u32 v = 0; v < records[i].length; v++)
			records[i].values[v] = get_be16(pdu + used + 2 + 2 * v);
		used += 2 + bytes;
	}
	if (used != pdu_len)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	return ELK_OK;
}

elk_result_t
elk_client_write_file_records(elk_client_t* client, uint8_t unit, const elk_client_file_record_t* records,
				 size_t count)
{
	u8	req[MODBUS_MAX_PDU] = { FC_WRITE_FILE_RECORD };
	u32	used = 2;

	if (!client)
		return ELK_ERR_INVALID;
	if (!records || count < 1)
		return fail(client, ELK_ERR_INVALID, "write at least one file record");
	for (size_t i = 0; i < count; i++)
	{
		if (!file_record_valid(&records[i]))
			return fail(client, ELK_ERR_INVALID, "file record %zu: file 1-65535, records 0-9999, length 1 or more, a buffer", i);
		/* The request PDU holds 253 bytes: function code, byte count and at most 251 of records. */
		if (used + 7 + 2u * records[i].length > sizeof(req))
			return fail(client, ELK_ERR_INVALID, "the file records do not fit one request (251 bytes)");
		req[used] = FILE_RECORD_REFERENCE;
		put_be16(req + used + 1, records[i].file);
		put_be16(req + used + 3, records[i].record);
		put_be16(req + used + 5, records[i].length);
		for (u32 v = 0; v < records[i].length; v++)
			put_be16(req + used + 7 + 2 * v, records[i].values[v]);
		used += 7 + 2u * records[i].length;
	}
	req[1] = (u8)(used - 2);
	return write_echo(client, unit, req, used, used);
}

elk_result_t
elk_client_read_fifo(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t* values, size_t cap,
			size_t* count)
{
	u8		req[3] = { FC_READ_FIFO_QUEUE };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	u32		n;
	elk_result_t	err;

	if (count)
		*count = 0;
	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 ||
	    !count ||
	    (cap && !values))
		return fail(client, ELK_ERR_INVALID, "read a FIFO of a unit other than 0 with a count");
	put_be16(req + 1, address);
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	/* [18][byte count 2][FIFO count 2][values], 31 at most */
	if (pdu_len < 5)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	n = get_be16(pdu + 3);
	if (n > 31 ||
	    get_be16(pdu + 1) != 2 + 2 * n ||
	    pdu_len != 5 + 2 * n)
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (n > cap)
		return fail(client, ELK_ERR_FRAME, "the FIFO holds %u values, more than the %zu-value buffer", n, cap);
	for (u32 i = 0; i < n; i++)
		values[i] = get_be16(pdu + 5 + 2 * i);
	*count = n;
	return ELK_OK;
}

elk_result_t
elk_client_canopen_request(elk_client_t* client, uint8_t unit, const uint8_t* request, size_t request_len,
			      uint8_t* reply, size_t cap, size_t* reply_len)
{
	u8		req[MODBUS_MAX_PDU] = { FC_ENCAPSULATED_INTERFACE_TRANSPORT, MEI_TYPE_CANOPEN };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (reply_len)
		*reply_len = 0;
	if (!client)
		return ELK_ERR_INVALID;
	if (!request ||
	    request_len < 1 ||
	    request_len > sizeof(req) - 2 ||
	    !reply_len ||
	    (cap && !reply))
		return fail(client, ELK_ERR_INVALID, "send 1-%zu request bytes with a reply length", sizeof(req) - 2);
	memcpy(req + 2, request, request_len);
	err = call(client, unit, req, 2 + (u32)request_len, pdu, &pdu_len);
	if (err == ELK_ERR_EXCEPTION &&
	    pdu_len >= 2 &&
	    pdu_len - 1 <= cap)
	{
		memcpy(reply, pdu + 1, pdu_len - 1);
		*reply_len = pdu_len - 1;
	}
	if (err != ELK_OK)
		return err;
	if (pdu_len == 0)
		return ELK_OK;	/* broadcast */
	/* [2B][0D][control][00][network id][node][index 2][subindex][start 2][count 2][data] */
	if (pdu_len < 12 ||
	    pdu[1] != MEI_TYPE_CANOPEN ||
	    pdu[2] != request[0])
		return fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu_len - 2 > cap)
		return fail(client, ELK_ERR_FRAME, "reply of %u bytes does not fit the %zu-byte buffer", pdu_len - 2, cap);
	memcpy(reply, pdu + 2, pdu_len - 2);
	*reply_len = pdu_len - 2;
	return ELK_OK;
}

/** @brief The register type of a target; the ELK_RANGED flag of a copied point type is ignored. */
static elk_value_type_t
target_type(const elk_target_t* t)
{
	return (elk_value_type_t)(t->type & ELK_TYPE_MASK);
}

/** @brief Registers a target of this type occupies; 0 for a type that has no register layout. */
static u32
target_registers(const elk_target_t* t)
{
	switch (target_type(t))
	{
		case ELK_TYPE_U16:
		case ELK_TYPE_S16:
		{
			return 1;
		}
		case ELK_TYPE_U32:
		case ELK_TYPE_S32:
		case ELK_TYPE_F32:
		{
			return 2;
		}
		case ELK_TYPE_U64:
		case ELK_TYPE_S64:
		case ELK_TYPE_F64:
		{
			return 4;
		}
		case ELK_TYPE_STRING:
		{
			return t->length >= 1 && t->length <= 123 ? t->length : 0;
		}
		case ELK_TYPE_BOOL:
		case ELK_TYPE_MASK:
		case ELK_RANGED:
		default:
		{
			return 0;
		}
	}
}

/**
 * @brief Checks that the target can be reached over Modbus and says whether it is a bit table.
 *
 * Sets the message of the client and returns false when it cannot.
 */
static bool
target_check(elk_client_t* client, const elk_target_t* t, bool* bits, u32* count)
{
	elk_space_t	space = t->id.modbus.space;

	if (space >= ELK_SPACE_COUNT ||
	    t->id.modbus.address > 0xFFFF)
	{
		fail(client, ELK_ERR_INVALID, "a Modbus target needs a table and an address below 65536");
		return false;
	}
	*bits = space == ELK_COIL || space == ELK_DISCRETE;
	if (*bits)
	{
		if (target_type(t) != ELK_TYPE_BOOL)
		{
			fail(client, ELK_ERR_INVALID, "a coil or discrete input target has type ELK_TYPE_BOOL");
			return false;
		}
		*count = 1;
		return true;
	}
	*count = target_registers(t);
	if (*count == 0)
	{
		fail(client, ELK_ERR_INVALID, "a register target needs a numeric type, or a string with length 1-123");
		return false;
	}
	return true;
}

static bool	value_as_integer(const elk_value_t* v, bool* neg, u64* mag);
static bool	integer_fits(elk_value_type_t type, bool neg, u64 mag);

/** @brief Parses the payload of an MQTT message as the target's type into @p value. */
static elk_result_t
mqtt_payload_to_value(elk_client_t* client, const elk_target_t* target, const u8* payload, u32 n, elk_value_t* value)
{
	elk_value_type_t	type = target_type(target);
	char			text[64];
	char*			end = NULL;
	bool			neg = false;
	u64			mag = 0;

	if (type == ELK_TYPE_STRING)
	{
		if (!value->text ||
		    n + 1 > value->text_size)
			return fail(client, ELK_ERR_INVALID, "the text buffer is too small: the payload takes %u bytes and a NUL", n);
		memcpy(value->text, payload, n);
		value->text[n] = '\0';
		value->kind = ELK_VALUE_TEXT;
		return ELK_OK;
	}
	if (n == 0 ||
	    n >= sizeof(text))
		return fail(client, ELK_ERR_FRAME, "the payload is not a %u-byte number or bool", (unsigned)sizeof(text));
	memcpy(text, payload, n);
	text[n] = '\0';
	if (type == ELK_TYPE_BOOL)
	{
		if (strcmp(text, "true") != 0 && strcmp(text, "1") != 0 &&
		    strcmp(text, "false") != 0 && strcmp(text, "0") != 0)
			return fail(client, ELK_ERR_FRAME, "the payload '%s' is not a bool (true, false, 1 or 0)", text);
		value->kind     = ELK_VALUE_BOOL;
		value->value.as_bool = text[0] == 't' || text[0] == '1';
		return ELK_OK;
	}
	if (type == ELK_TYPE_F32 ||
	    type == ELK_TYPE_F64)
	{
		value->value.as_f64 = strtod(text, &end);
		if (end == text || *end != '\0')
			return fail(client, ELK_ERR_FRAME, "the payload '%s' is not a number", text);
		value->kind = ELK_VALUE_FLOAT;
		return ELK_OK;
	}
	neg = text[0] == '-';
	if (text[neg] < '0' || text[neg] > '9')
		return fail(client, ELK_ERR_FRAME, "the payload '%s' is not a whole number", text);
	for (const char* d = text + neg; *d; d++)
	{
		if (*d < '0' ||
		    *d > '9' ||
		    mag > (UINT64_MAX - (u64)(*d - '0')) / 10)
			return fail(client, ELK_ERR_FRAME, "the payload '%s' is not a whole number in the range of the type", text);
		mag = mag * 10 + (u64)(*d - '0');
	}
	if (!integer_fits(type, neg, mag))
		return fail(client, ELK_ERR_FRAME, "the payload '%s' is not a whole number in the range of the type", text);
	if (type == ELK_TYPE_U16 || type == ELK_TYPE_U32 || type == ELK_TYPE_U64)
	{
		value->kind   = ELK_VALUE_UINT;
		value->value.as_u64 = mag;
	}
	else
	{
		value->kind   = ELK_VALUE_INT;
		value->value.as_s64 = (s64)(neg ? (u64)0 - mag : mag);
	}
	return ELK_OK;
}

/** @brief The payload text of a value for the target's type; returns its length, or 0 after setting the message. */
static u32
mqtt_value_to_payload(elk_client_t* client, const elk_target_t* target, const elk_value_t* value, u8 out[256])
{
	elk_value_type_t	type = target_type(target);
	bool			neg = false;
	u64			mag = 0;
	char			text[64];

	if (type == ELK_TYPE_STRING)
	{
		size_t	n = value->kind == ELK_VALUE_TEXT && value->text ? strlen(value->text) : 0;

		if (value->kind != ELK_VALUE_TEXT ||
		    !value->text)
			fail(client, ELK_ERR_INVALID, "a string takes a value of kind ELK_VALUE_TEXT with text");
		else if (n == 0 || n > 200)
			fail(client, ELK_ERR_INVALID, "the text is 1 to 200 bytes");
		else
		{
			memcpy(out, value->text, n);
			return (u32)n;
		}
		return 0;
	}
	if (type == ELK_TYPE_BOOL)
	{
		if (value->kind != ELK_VALUE_BOOL)
		{
			fail(client, ELK_ERR_INVALID, "a bool takes a value of kind ELK_VALUE_BOOL");
			return 0;
		}
		snprintf(text, sizeof(text), "%s", value->value.as_bool ? "true" : "false");
	}
	else if (type == ELK_TYPE_F32 ||
		 type == ELK_TYPE_F64)
	{
		double	d;

		if (value->kind == ELK_VALUE_FLOAT)
			d = value->value.as_f64;
		else if (value_as_integer(value, &neg, &mag))
			d = neg ? -(double)mag : (double)mag;
		else
		{
			fail(client, ELK_ERR_INVALID, "a float takes a number");
			return 0;
		}
		mqtt_float_text(text, sizeof(text), d, type == ELK_TYPE_F32);
	}
	else
	{
		if (!value_as_integer(value, &neg, &mag))
		{
			fail(client, ELK_ERR_INVALID, "an integer takes a whole number");
			return 0;
		}
		if (!integer_fits(type, neg, mag))
		{
			fail(client, ELK_ERR_INVALID, "the value is outside the range of the type");
			return 0;
		}
		snprintf(text, sizeof(text), "%s%llu", neg ? "-" : "", (unsigned long long)mag);
	}
	memcpy(out, text, strlen(text));
	return (u32)strlen(text);
}

/** @brief elk_client_read()/elk_client_write() on an MQTT client: the topic is the target's `id.mqtt`. */
static bool
mqtt_target_ok(elk_client_t* client, const elk_target_t* target)
{
	if (!target->id.mqtt ||
	    !target->id.mqtt[0])
	{
		fail(client, ELK_ERR_INVALID, "an MQTT target needs id.mqtt, the topic");
		return false;
	}
	if (target_type(target) == ELK_TYPE_MASK ||
	    (int)target_type(target) > ELK_TYPE_STRING)
	{
		fail(client, ELK_ERR_INVALID, "the target has no valid type");
		return false;
	}
	return true;
}

elk_result_t
elk_client_read(elk_client_t* client, const elk_target_t* target, elk_value_t* value)
{
	bool		bits = false;
	u32		count = 0;
	u16		regs[123];
	u16		address;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (!target ||
	    !value)
		return fail(client, ELK_ERR_INVALID, "a target and a value are required");
	if (client_transport(client) == ELK_TRANSPORT_MQTT)
	{
		u8		reply[512];
		u32		n = 0;

		if (!mqtt_target_ok(client, target))
			return ELK_ERR_INVALID;
		err = client_mqtt_read(client, target->id.mqtt, reply, sizeof(reply), &n);
		return err != ELK_OK ? err : mqtt_payload_to_value(client, target, reply, n, value);
	}
	if (!target_check(client, target, &bits, &count))
		return ELK_ERR_INVALID;
	if (target_type(target) == ELK_TYPE_STRING &&
	    (!value->text || value->text_size == 0))
		return fail(client, ELK_ERR_INVALID, "reading a string needs a text buffer of 2 * length + 1 bytes");
	address = (u16)target->id.modbus.address;
	if (bits)
	{
		u8	bit = 0;

		err = target->id.modbus.space == ELK_COIL
			? elk_client_read_coils(client, target->unit, address, 1, &bit)
			: elk_client_read_discrete_inputs(client, target->unit, address, 1, &bit);
		if (err != ELK_OK)
			return err;
		value->kind    = ELK_VALUE_BOOL;
		value->value.as_bool = bit != 0;
		return ELK_OK;
	}
	err = target->id.modbus.space == ELK_HOLDING
		? elk_client_read_holding_registers(client, target->unit, address, (u16)count, regs)
		: elk_client_read_input_registers(client, target->unit, address, (u16)count, regs);
	if (err != ELK_OK)
		return err;
	switch (target_type(target))
	{
		case ELK_TYPE_STRING:
		{
			if (elk_registers_to_text(regs, count, target->byte_order, value->text, value->text_size) != ELK_OK)
				return fail(client, ELK_ERR_INVALID, "the text buffer is too small, 2 * length + 1 bytes hold any text");
			value->kind = ELK_VALUE_TEXT;
		} break;
		case ELK_TYPE_U64:
		case ELK_TYPE_S64:
		{
			u64	bits64 = 0;

			elk_registers_to_u64(regs, target->word_order, target->byte_order, &bits64);
			if (target_type(target) == ELK_TYPE_U64)
			{
				value->kind   = ELK_VALUE_UINT;
				value->value.as_u64 = bits64;
			}
			else
			{
				value->kind   = ELK_VALUE_INT;
				value->value.as_s64 = (s64)bits64;
			}
		} break;
		case ELK_TYPE_U16:
		case ELK_TYPE_U32:
		{
			double	d = 0;

			elk_registers_to_value(regs, target_type(target), target->word_order, target->byte_order, &d);
			value->kind   = ELK_VALUE_UINT;
			value->value.as_u64 = (u64)d;
		} break;
		case ELK_TYPE_S16:
		case ELK_TYPE_S32:
		{
			double	d = 0;

			elk_registers_to_value(regs, target_type(target), target->word_order, target->byte_order, &d);
			value->kind   = ELK_VALUE_INT;
			value->value.as_s64 = (s64)d;
		} break;
		case ELK_TYPE_F32:
		case ELK_TYPE_F64:
		{
			elk_registers_to_value(regs, target_type(target), target->word_order, target->byte_order, &value->value.as_f64);
			value->kind = ELK_VALUE_FLOAT;
		} break;
		case ELK_TYPE_BOOL:
		case ELK_TYPE_MASK:
		case ELK_RANGED:
		default:
		{
			INVALID_CODE_PATH;
		}
	}
	return ELK_OK;
}

/** @brief A number as a sign and a magnitude when it is a whole number that fits 64 bits; false otherwise. */
static bool
value_as_integer(const elk_value_t* v, bool* neg, u64* mag)
{
	switch (v->kind)
	{
		case ELK_VALUE_UINT:
		{
			*neg = false;
			*mag = v->value.as_u64;
			return true;
		}
		case ELK_VALUE_INT:
		{
			*neg = v->value.as_s64 < 0;
			*mag = *neg ? (u64)0 - (u64)v->value.as_s64 : (u64)v->value.as_s64;
			return true;
		}
		case ELK_VALUE_FLOAT:
		{
			double	f = v->value.as_f64;
			double	g = f < 0 ? -f : f;

			if (!(g < 18446744073709551616.0) ||	/* also NaN */
			    (double)(u64)g != g)
				return false;
			*mag = (u64)g;
			*neg = f < 0 && *mag != 0;
			return true;
		}
		case ELK_VALUE_BOOL:
		case ELK_VALUE_TEXT:
		default:
		{
			return false;
		}
	}
}

/** @brief Whether the whole number sign/mag lies in the range of an integer register type. */
static bool
integer_fits(elk_value_type_t type, bool neg, u64 mag)
{
	switch (type)
	{
		case ELK_TYPE_U16:
		{
			return !neg && mag <= 0xFFFF;
		}
		case ELK_TYPE_S16:
		{
			return mag <= (neg ? 0x8000u : 0x7FFFu);
		}
		case ELK_TYPE_U32:
		{
			return !neg && mag <= 0xFFFFFFFFu;
		}
		case ELK_TYPE_S32:
		{
			return mag <= (neg ? 0x80000000u : 0x7FFFFFFFu);
		}
		case ELK_TYPE_U64:
		{
			return !neg;
		}
		case ELK_TYPE_S64:
		{
			return mag <= (neg ? (u64)1 << 63 : ((u64)1 << 63) - 1);
		}
		case ELK_TYPE_F32:
		case ELK_TYPE_F64:
		case ELK_TYPE_BOOL:
		case ELK_TYPE_STRING:
		case ELK_TYPE_MASK:
		case ELK_RANGED:
		default:
		{
			return false;
		}
	}
}

elk_result_t
elk_client_write(elk_client_t* client, const elk_target_t* target, const elk_value_t* value)
{
	bool		bits = false;
	u32		count = 0;
	u16		regs[123];
	u16		address;

	if (!client)
		return ELK_ERR_INVALID;
	if (!target ||
	    !value)
		return fail(client, ELK_ERR_INVALID, "a target and a value are required");
	if (client_transport(client) == ELK_TRANSPORT_MQTT)
	{
		u8	payload[256];
		u32	n;

		if (!mqtt_target_ok(client, target))
			return ELK_ERR_INVALID;
		n = mqtt_value_to_payload(client, target, value, payload);
		return n == 0 ? ELK_ERR_INVALID : client_mqtt_write(client, target->id.mqtt, payload, n);
	}
	if (!target_check(client, target, &bits, &count))
		return ELK_ERR_INVALID;
	if (target->id.modbus.space == ELK_DISCRETE ||
	    target->id.modbus.space == ELK_INPUT)
		return fail(client, ELK_ERR_INVALID, "only coils and holding registers can be written");
	address = (u16)target->id.modbus.address;
	if (bits)
	{
		if (value->kind != ELK_VALUE_BOOL)
			return fail(client, ELK_ERR_INVALID, "a coil takes a value of kind ELK_VALUE_BOOL");
		return elk_client_write_coil(client, target->unit, address, value->value.as_bool);
	}
	if (target_type(target) == ELK_TYPE_STRING)
	{
		if (value->kind != ELK_VALUE_TEXT ||
		    !value->text)
			return fail(client, ELK_ERR_INVALID, "a string takes a value of kind ELK_VALUE_TEXT with text");
		if (elk_text_to_registers(value->text, count, target->byte_order, regs) != ELK_OK)
			return fail(client, ELK_ERR_INVALID, "the text is longer than 2 * length bytes");
	}
	else if (target_type(target) == ELK_TYPE_F32 ||
		 target_type(target) == ELK_TYPE_F64)
	{
		bool	neg = false;
		u64	mag = 0;
		double	d;

		if (value->kind == ELK_VALUE_FLOAT)
			d = value->value.as_f64;
		else if (value_as_integer(value, &neg, &mag))
			d = neg ? -(double)mag : (double)mag;
		else
			return fail(client, ELK_ERR_INVALID, "a float register takes a number");
		elk_value_to_registers(d, target_type(target), target->word_order, target->byte_order, regs, NULL);
	}
	else
	{
		bool	neg = false;
		u64	mag = 0;

		if (!value_as_integer(value, &neg, &mag))
			return fail(client, ELK_ERR_INVALID, "an integer register takes a whole number");
		if (!integer_fits(target_type(target), neg, mag))
			return fail(client, ELK_ERR_INVALID, "the value is outside the range of the type");
		if (target_type(target) == ELK_TYPE_U64 ||
		    target_type(target) == ELK_TYPE_S64)
			elk_u64_to_registers(neg ? (u64)0 - mag : mag, target->word_order, target->byte_order, regs);
		else
			elk_value_to_registers(neg ? -(double)mag : (double)mag, target_type(target),
					       target->word_order, target->byte_order, regs, NULL);
	}
	if (count == 1)
		return elk_client_write_register(client, target->unit, address, regs[0]);
	return elk_client_write_registers(client, target->unit, address, (u16)count, regs);
}
