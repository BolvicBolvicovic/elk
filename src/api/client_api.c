/**
 * @file
 * @brief Public C client API (include/elk.h, "Client"): function code encoding and reply
 *        checking over the client transport.
 */
#include "elk.h"
#include "util/ids.h"
#include "util/rs485.h"
#include "api/client_mqtt_api.h"
#include "client/client.h"
#include "modbus/bytes.h"
#include "modbus/mbap.h"
#include "modbus/mei_canopen.h"
#include "modbus/pdu.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

elk_result_t
elk_client_open(const elk_client_options_t* options, elk_client_t** out)
{
	*out = NULL;
	if (!options)
	{
		client_detached_errorf("options are required");
		return ELK_ERR_INVALID;
	}
	return client_new(options, out);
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
elk_modbus_last_exception(const elk_client_t* client)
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

#define BAD_REPLY	"reply to function code 0x%02X does not match the request"

static elk_result_t
modbus_raw(elk_client_t* client, elk_modbus_request_t* request)
{
	u8		req[MODBUS_MAX_PDU];
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;
	const u8*	data = request->payload.raw.data;
	size_t		data_len = request->payload.raw.data_len;

	request->payload.raw.reply_len = 0;
	if (request->payload.raw.function_code == 0 ||
	    request->payload.raw.function_code > 127 ||
	    data_len > sizeof(req) - 1 ||
	    (data_len && !data) ||
	    (request->payload.raw.reply_cap && !request->payload.raw.reply))
		return client_fail(client, ELK_ERR_INVALID, "a request needs a function code 1-127 and at most 252 data bytes");
	req[0] = request->payload.raw.function_code;
	if (data_len)
		memcpy(req + 1, data, data_len);
	err = call(client, request->unit, req, (u32)data_len + 1, pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len == 0)
		return ELK_OK;	/* broadcast */
	if (pdu_len - 1 > request->payload.raw.reply_cap)
		return client_fail(client, ELK_ERR_FRAME, "reply of %u data bytes does not fit the %zu-byte buffer",
				 pdu_len - 1, request->payload.raw.reply_cap);
	if (pdu_len > 1)
		memcpy(request->payload.raw.reply, pdu + 1, pdu_len - 1);
	request->payload.raw.reply_len = pdu_len - 1;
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
		return client_fail(client, ELK_ERR_INVALID, "read 1-%d bits from a unit other than 0 into a buffer", MB_MAX_READ_BITS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2 + bytes || pdu[1] != bytes)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, fc);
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
		return client_fail(client, ELK_ERR_INVALID, "read 1-%d registers from a unit other than 0 into a buffer",
			      MB_MAX_READ_REGISTERS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2u + 2u * count || pdu[1] != 2 * count)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, fc);
	for (u32 i = 0; i < count; i++)
		values[i] = get_be16(pdu + 2 + 2 * i);
	return ELK_OK;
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
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	return ELK_OK;
}

static elk_result_t
write_coil(elk_client_t* client, uint8_t unit, uint16_t address, bool on)
{
	u8 req[5] = { FC_WRITE_SINGLE_COIL };

	put_be16(req + 1, address);
	put_be16(req + 3, on ? 0xFF00 : 0x0000);
	return write_echo(client, unit, req, sizeof(req), sizeof(req));
}

static elk_result_t
write_register(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t value)
{
	u8 req[5] = { FC_WRITE_SINGLE_REGISTER };

	put_be16(req + 1, address);
	put_be16(req + 3, value);
	return write_echo(client, unit, req, sizeof(req), sizeof(req));
}

static elk_result_t
modbus_mask_write_register(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t and_mask,
				  uint16_t or_mask)
{
	u8 req[7] = { FC_MASK_WRITE_REGISTER };

	put_be16(req + 1, address);
	put_be16(req + 3, and_mask);
	put_be16(req + 5, or_mask);
	return write_echo(client, unit, req, sizeof(req), sizeof(req));
}

static elk_result_t
write_coils(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
			  const uint8_t* values)
{
	u8	req[6 + (MB_MAX_WRITE_BITS + 7) / 8] = { FC_WRITE_MULTIPLE_COILS };
	u32	bytes = ((u32)count + 7) / 8;

	if (!client)
		return ELK_ERR_INVALID;
	if (!values ||
	    count < 1 ||
	    count > MB_MAX_WRITE_BITS)
		return client_fail(client, ELK_ERR_INVALID, "write 1-%d coils from a buffer", MB_MAX_WRITE_BITS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	req[5] = (u8)bytes;
	for (u32 i = 0; i < count; i++)
		if (values[i])
			req[6 + i / 8] |= (u8)(1u << (i % 8));
	return write_echo(client, unit, req, 6 + bytes, 5);
}

static elk_result_t
write_registers(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t count,
			      const uint16_t* values)
{
	u8 req[6 + 2 * MB_MAX_WRITE_REGISTERS] = { FC_WRITE_MULTIPLE_REGISTERS };

	if (!client)
		return ELK_ERR_INVALID;
	if (!values ||
	    count < 1 ||
	    count > MB_MAX_WRITE_REGISTERS)
		return client_fail(client, ELK_ERR_INVALID, "write 1-%d registers from a buffer", MB_MAX_WRITE_REGISTERS);
	put_be16(req + 1, address);
	put_be16(req + 3, count);
	req[5] = (u8)(2 * count);
	for (u32 i = 0; i < count; i++)
		put_be16(req + 6 + 2 * i, values[i]);
	return write_echo(client, unit, req, 6 + 2u * count, 5);
}

static elk_result_t
modbus_read_write_registers(elk_client_t* client, uint8_t unit, uint16_t read_address,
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
		return client_fail(client, ELK_ERR_INVALID, "read 1-%d and write 1-121 registers, from a unit other than 0, with buffers",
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
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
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

static elk_result_t
modbus_read_device_identification(elk_client_t* client, uint8_t unit, uint8_t read_code,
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
		return client_fail(client, ELK_ERR_INVALID, "read the device identification (code 1-4) from a unit other than 0 with a length");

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
			return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
		used = walk_objects(pdu + 7, pdu_len - 7, pdu[6], &last_id);
		if (used == 0 ||
		    used != pdu_len - 7 ||
		    (pdu[4] == 0xFF && (read_code == 4 || pdu[5] <= last_id)))
			return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
		if (total + used > cap)
			return client_fail(client, ELK_ERR_FRAME,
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
	return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, FC_ENCAPSULATED_INTERFACE_TRANSPORT);
}

static elk_result_t
modbus_read_exception_status(elk_client_t* client, uint8_t unit, uint8_t* status)
{
	static const u8	req[] = { FC_READ_EXCEPTION_STATUS };
	u8		pdu[MODBUS_MAX_PDU];
	u32		pdu_len = 0;
	elk_result_t	err;

	if (!client)
		return ELK_ERR_INVALID;
	if (unit == 0 || !status)
		return client_fail(client, ELK_ERR_INVALID, "read the exception status of a unit other than 0 into a buffer");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 2)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	*status = pdu[1];
	return ELK_OK;
}

static elk_result_t
modbus_diagnostics(elk_client_t* client, uint8_t unit, uint16_t sub_function, const uint8_t* data,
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
		return client_fail(client, ELK_ERR_INVALID, "send at most %zu data bytes with a reply length", sizeof(req) - 3);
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
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu_len - 3 > cap)
		return client_fail(client, ELK_ERR_FRAME, "reply of %u data bytes does not fit the %zu-byte buffer", pdu_len - 3, cap);
	if (pdu_len > 3)
		memcpy(out, pdu + 3, pdu_len - 3);
	*out_len = pdu_len - 3;
	return ELK_OK;
}

static elk_result_t
modbus_get_comm_event_counter(elk_client_t* client, uint8_t unit, uint16_t* status,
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
		return client_fail(client, ELK_ERR_INVALID, "read the event counter of a unit other than 0 into buffers");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len != 5)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	*status      = get_be16(pdu + 1);
	*event_count = get_be16(pdu + 3);
	return ELK_OK;
}

static elk_result_t
modbus_get_comm_event_log(elk_client_t* client, uint8_t unit, uint16_t* status,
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
		return client_fail(client, ELK_ERR_INVALID, "read the event log of a unit other than 0 into buffers");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	/* [0C][byte count][status 2][events 2][messages 2][event bytes, at most 64] */
	if (pdu_len < 8 ||
	    pdu[1] < 6 ||
	    pdu[1] > 6 + 64 ||
	    pdu_len != 2u + pdu[1])
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu[1] - 6u > cap)
		return client_fail(client, ELK_ERR_FRAME, "the event log (%u bytes) does not fit the %zu-byte buffer", pdu[1] - 6u, cap);
	*status        = get_be16(pdu + 2);
	*event_count   = get_be16(pdu + 4);
	*message_count = get_be16(pdu + 6);
	if (pdu[1] > 6)
		memcpy(events, pdu + 8, pdu[1] - 6u);
	*events_len = pdu[1] - 6u;
	return ELK_OK;
}

static elk_result_t
modbus_report_server_id(elk_client_t* client, uint8_t unit, uint8_t* out, size_t cap, size_t* out_len)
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
		return client_fail(client, ELK_ERR_INVALID, "read the server id of a unit other than 0 with a length");
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	if (pdu_len < 2 || pdu_len != 2u + pdu[1])
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu[1] > cap)
		return client_fail(client, ELK_ERR_FRAME, "the server id report (%u bytes) does not fit the %zu-byte buffer", pdu[1], cap);
	if (pdu[1])
		memcpy(out, pdu + 2, pdu[1]);
	*out_len = pdu[1];
	return ELK_OK;
}

/* One sub-request of FC 14/15 must name a record range that exists in the protocol. */
static inline bool
file_record_valid(const elk_modbus_client_file_record_t* r)
{
	return r->file >= 1 &&
	       r->length >= 1 &&
	       (u32)r->record + r->length - 1 <= 9999 &&
	       r->values;
}

static elk_result_t
modbus_read_file_records(elk_client_t* client, uint8_t unit, const elk_modbus_client_file_record_t* records,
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
		return client_fail(client, ELK_ERR_INVALID, "read 1-35 file records from a unit other than 0");
	for (size_t i = 0; i < count; i++)
	{
		if (!file_record_valid(&records[i]))
			return client_fail(client, ELK_ERR_INVALID, "file record %zu: file 1-65535, records 0-9999, length 1 or more, a buffer", i);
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
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	used = 2;
	for (size_t i = 0; i < count; i++)
	{
		u32 bytes = 2u * records[i].length;

		if (used + 2 + bytes > pdu_len ||
		    pdu[used] != 1 + bytes ||
		    pdu[used + 1] != FILE_RECORD_REFERENCE)
			return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
		for (u32 v = 0; v < records[i].length; v++)
			records[i].values[v] = get_be16(pdu + used + 2 + 2 * v);
		used += 2 + bytes;
	}
	if (used != pdu_len)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	return ELK_OK;
}

static elk_result_t
modbus_write_file_records(elk_client_t* client, uint8_t unit, const elk_modbus_client_file_record_t* records,
				 size_t count)
{
	u8	req[MODBUS_MAX_PDU] = { FC_WRITE_FILE_RECORD };
	u32	used = 2;

	if (!client)
		return ELK_ERR_INVALID;
	if (!records || count < 1)
		return client_fail(client, ELK_ERR_INVALID, "write at least one file record");
	for (size_t i = 0; i < count; i++)
	{
		if (!file_record_valid(&records[i]))
			return client_fail(client, ELK_ERR_INVALID, "file record %zu: file 1-65535, records 0-9999, length 1 or more, a buffer", i);
		/* The request PDU holds 253 bytes: function code, byte count and at most 251 of records. */
		if (used + 7 + 2u * records[i].length > sizeof(req))
			return client_fail(client, ELK_ERR_INVALID, "the file records do not fit one request (251 bytes)");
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

static elk_result_t
modbus_read_fifo(elk_client_t* client, uint8_t unit, uint16_t address, uint16_t* values, size_t cap,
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
		return client_fail(client, ELK_ERR_INVALID, "read a FIFO of a unit other than 0 with a count");
	put_be16(req + 1, address);
	err = call(client, unit, req, sizeof(req), pdu, &pdu_len);
	if (err != ELK_OK)
		return err;
	/* [18][byte count 2][FIFO count 2][values], 31 at most */
	if (pdu_len < 5)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	n = get_be16(pdu + 3);
	if (n > 31 ||
	    get_be16(pdu + 1) != 2 + 2 * n ||
	    pdu_len != 5 + 2 * n)
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (n > cap)
		return client_fail(client, ELK_ERR_FRAME, "the FIFO holds %u values, more than the %zu-value buffer", n, cap);
	for (u32 i = 0; i < n; i++)
		values[i] = get_be16(pdu + 5 + 2 * i);
	*count = n;
	return ELK_OK;
}

static elk_result_t
modbus_canopen_request(elk_client_t* client, uint8_t unit, const uint8_t* request, size_t request_len,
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
		return client_fail(client, ELK_ERR_INVALID, "send 1-%zu request bytes with a reply length", sizeof(req) - 2);
	memcpy(req + 2, request, request_len);
	err = call(client, unit, req, 2 + (u32)request_len, pdu, &pdu_len);
	if (err == ELK_ERR_MODBUS_EXCEPTION &&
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
		return client_fail(client, ELK_ERR_FRAME, BAD_REPLY, req[0]);
	if (pdu_len - 2 > cap)
		return client_fail(client, ELK_ERR_FRAME, "reply of %u bytes does not fit the %zu-byte buffer", pdu_len - 2, cap);
	memcpy(reply, pdu + 2, pdu_len - 2);
	*reply_len = pdu_len - 2;
	return ELK_OK;
}

elk_result_t
elk_modbus_request(elk_client_t* client, elk_modbus_request_t* request)
{
	u8 unit;

	if (!client ||
	    !request)
		return ELK_ERR_INVALID;
	unit = request->unit;
	switch (request->kind)
	{
	case ELK_MODBUS_REQUEST_RAW: {
		return modbus_raw(client, request);
	} break;
	case ELK_MODBUS_REQUEST_MASK_WRITE_REGISTER: {
		return modbus_mask_write_register(client, unit, request->payload.mask_write_register.address,
						  request->payload.mask_write_register.and_mask,
						  request->payload.mask_write_register.or_mask);
	} break;
	case ELK_MODBUS_REQUEST_READ_WRITE_REGISTERS: {
		return modbus_read_write_registers(client, unit, request->payload.read_write_registers.read_address,
						   request->payload.read_write_registers.read_count,
						   request->payload.read_write_registers.read_values,
						   request->payload.read_write_registers.write_address,
						   request->payload.read_write_registers.write_count,
						   request->payload.read_write_registers.write_values);
	} break;
	case ELK_MODBUS_REQUEST_READ_DEVICE_IDENTIFICATION: {
		return modbus_read_device_identification(client, unit, request->payload.read_device_identification.read_code,
							 request->payload.read_device_identification.object_id,
							 request->payload.read_device_identification.out,
							 request->payload.read_device_identification.cap,
							 &request->payload.read_device_identification.out_len,
							 &request->payload.read_device_identification.conformity);
	} break;
	case ELK_MODBUS_REQUEST_READ_EXCEPTION_STATUS: {
		return modbus_read_exception_status(client, unit, &request->payload.read_exception_status.status);
	} break;
	case ELK_MODBUS_REQUEST_DIAGNOSTICS: {
		return modbus_diagnostics(client, unit, request->payload.diagnostics.sub_function,
					  request->payload.diagnostics.data, request->payload.diagnostics.data_len,
					  request->payload.diagnostics.out, request->payload.diagnostics.cap,
					  &request->payload.diagnostics.out_len);
	} break;
	case ELK_MODBUS_REQUEST_GET_COMM_EVENT_COUNTER: {
		return modbus_get_comm_event_counter(client, unit, &request->payload.get_comm_event_counter.status,
						     &request->payload.get_comm_event_counter.event_count);
	} break;
	case ELK_MODBUS_REQUEST_GET_COMM_EVENT_LOG: {
		return modbus_get_comm_event_log(client, unit, &request->payload.get_comm_event_log.status,
						 &request->payload.get_comm_event_log.event_count,
						 &request->payload.get_comm_event_log.message_count,
						 request->payload.get_comm_event_log.events,
						 request->payload.get_comm_event_log.cap,
						 &request->payload.get_comm_event_log.events_len);
	} break;
	case ELK_MODBUS_REQUEST_REPORT_SERVER_ID: {
		return modbus_report_server_id(client, unit, request->payload.report_server_id.out,
					       request->payload.report_server_id.cap,
					       &request->payload.report_server_id.out_len);
	} break;
	case ELK_MODBUS_REQUEST_READ_FILE_RECORDS: {
		return modbus_read_file_records(client, unit, request->payload.file_records.records,
						request->payload.file_records.count);
	} break;
	case ELK_MODBUS_REQUEST_WRITE_FILE_RECORDS: {
		return modbus_write_file_records(client, unit, request->payload.file_records.records,
						 request->payload.file_records.count);
	} break;
	case ELK_MODBUS_REQUEST_READ_FIFO: {
		return modbus_read_fifo(client, unit, request->payload.read_fifo.address,
					request->payload.read_fifo.values, request->payload.read_fifo.cap,
					&request->payload.read_fifo.count);
	} break;
	case ELK_MODBUS_REQUEST_CANOPEN: {
		return modbus_canopen_request(client, unit, request->payload.canopen.request,
					      request->payload.canopen.request_len, request->payload.canopen.reply,
					      request->payload.canopen.cap, &request->payload.canopen.reply_len);
	} break;
	default: {
		return client_fail(client, ELK_ERR_INVALID, "unknown request kind %d", (int)request->kind);
	} break;
	}
}

/* The registers a target of this type takes on a server (a string: its length), or 0 for a type
 * that has no register encoding. */
static u32
target_registers(const elk_target_t* target)
{
	switch ((elk_value_type_t)((unsigned)target->type & ELK_TYPE_MASK))
	{
		case ELK_TYPE_U16:
		case ELK_TYPE_S16:	return 1;
		case ELK_TYPE_U32:
		case ELK_TYPE_S32:
		case ELK_TYPE_F32:	return 2;
		case ELK_TYPE_U64:
		case ELK_TYPE_S64:
		case ELK_TYPE_F64:	return 4;
		case ELK_TYPE_STRING:	return target->length >= 1 && target->length <= 123 ? target->length : 0;
		case ELK_TYPE_BOOL:
		default:		return 0;
	}
}

/* The Modbus id of the target, or NULL when it has none. */
static const elk_id_t*
modbus_id(const elk_target_t* target)
{
	return ids_find(target->ids, ELK_PROTOCOL_COUNT, ELK_PROTOCOL_MODBUS);
}

/* Checks the target of elk_client_read() and elk_client_write() and returns the registers of one
 * value (0 for a bit table, where one bit is the value), or -1 after recording why not. The values
 * of the target are *count (0 is 1), and all of them must fit one request. */
static int
target_check(elk_client_t* client, const elk_target_t* target, bool write, u32* count)
{
	elk_modbus_space_t	space;
	u32		width = 0;
	u32		limit = 0;

	if (!modbus_id(target))
		return client_fail(client, ELK_ERR_INVALID, "the target has no Modbus id: set ids"), -1;
	if (target->device.protocol != ELK_PROTOCOL_MODBUS ||
	    target->device.address > 255)
		return client_fail(client, ELK_ERR_INVALID,
				   "the target names no device: set device to ELK_MODBUS_UNIT(0-255)"), -1;
	space  = modbus_id(target)->space;
	*count = target->count ? target->count : 1;
	if (space != ELK_MODBUS_COIL &&
	    space != ELK_MODBUS_DISCRETE &&
	    space != ELK_MODBUS_HOLDING &&
	    space != ELK_MODBUS_INPUT)
		return client_fail(client, ELK_ERR_INVALID, "the target has no Modbus table"), -1;
	if (write &&
	    (space == ELK_MODBUS_DISCRETE || space == ELK_MODBUS_INPUT))
		return client_fail(client, ELK_ERR_INVALID, "the discrete and input tables are read-only"), -1;
	if (modbus_id(target)->address > 0xFFFF)
		return client_fail(client, ELK_ERR_INVALID, "the address %u is above 65535", modbus_id(target)->address), -1;
	if (space == ELK_MODBUS_COIL ||
	    space == ELK_MODBUS_DISCRETE)
	{
		limit = write ? 1968 : 2000;
		if (*count > limit)
			return client_fail(client, ELK_ERR_INVALID, "a request takes at most %u bits", limit), -1;
		if (modbus_id(target)->address + *count > 0x10000)
			return client_fail(client, ELK_ERR_INVALID, "the target runs past address 65535"), -1;
		return 0;
	}
	width = target_registers(target);
	if (width == 0)
		return client_fail(client, ELK_ERR_INVALID, "the target's type has no register encoding "
			    "(or a string length outside 1-123)"), -1;
	if (*count > 1 &&
	    ((unsigned)target->type & ELK_TYPE_MASK) == ELK_TYPE_STRING)
		return client_fail(client, ELK_ERR_INVALID, "a string is one value: count must be 0 or 1"), -1;
	limit = write ? 123 : 125;
	if (*count > limit ||
	    width * *count > limit)
		return client_fail(client, ELK_ERR_INVALID, "a request takes at most %u registers (the target needs %u)",
				   limit, width * *count), -1;
	if (modbus_id(target)->address + width * *count > 0x10000)
		return client_fail(client, ELK_ERR_INVALID, "the target runs past address 65535"), -1;
	return (int)width;
}

elk_result_t
elk_client_read(elk_client_t* client, const elk_target_t* target, elk_value_t* out)
{
	uint16_t	regs[125] = { 0 };
	uint8_t		bits[2000] = { 0 };
	elk_value_type_t type;
	elk_result_t	result = ELK_OK;
	u8		unit = 0;
	u32		count = 0;
	int		width = 0;

	if (!client ||
	    !target ||
	    !out)
		return ELK_ERR_INVALID;
	if (client_transport(client) == ELK_TRANSPORT_MQTT)
		return client_value_mqtt_read(client, target, out);
	width = target_check(client, target, false, &count);
	if (width < 0)
		return ELK_ERR_INVALID;
	unit = (u8)target->device.address;
	if (width == 0)
	{
		result = read_bits(client, modbus_id(target)->space == ELK_MODBUS_COIL ? FC_READ_COILS : FC_READ_DISCRETE_INPUTS,
				   unit, (uint16_t)modbus_id(target)->address, (uint16_t)count, bits);
		if (result != ELK_OK)
			return result;
		for (u32 i = 0; i < count; i++)
		{
			memset(&out[i].value, 0, sizeof(out[i].value));
			out[i].type          = ELK_TYPE_BOOL;
			out[i].value.as_bool = bits[i] != 0;
		}
		return ELK_OK;
	}
	result = read_registers(client, modbus_id(target)->space == ELK_MODBUS_HOLDING ? FC_READ_HOLDING_REGISTERS : FC_READ_INPUT_REGISTERS,
				unit, (uint16_t)modbus_id(target)->address, (uint16_t)((u32)width * count), regs);
	if (result != ELK_OK)
		return result;
	type = (elk_value_type_t)((unsigned)target->type & ELK_TYPE_MASK);
	for (u32 i = 0; i < count; i++)
	{
		result = elk_modbus_registers_to_value(regs + i * (u32)width, (size_t)width, type,
						   target->word_order, target->byte_order, &out[i]);
		if (result == ELK_ERR_NOMEM)
			return client_fail(client, ELK_ERR_INVALID, "the text buffer is too small (%d bytes hold any text)", 2 * width + 1);
		if (result != ELK_OK)
			return client_fail(client, result, "cannot decode the registers (a text needs a buffer in the value)");
	}
	return ELK_OK;
}

elk_result_t
elk_client_write(elk_client_t* client, const elk_target_t* target, const elk_value_t* value)
{
	uint16_t	regs[123];
	uint8_t		bits[1968];
	elk_result_t	result = ELK_OK;
	u8		unit = 0;
	u32		count = 0;
	int		width = 0;

	if (!client ||
	    !target ||
	    !value)
		return ELK_ERR_INVALID;
	if (client_transport(client) == ELK_TRANSPORT_MQTT)
		return client_value_mqtt_write(client, target, value);
	width = target_check(client, target, true, &count);
	if (width < 0)
		return ELK_ERR_INVALID;
	unit = (u8)target->device.address;
	if (width == 0)
	{
		for (u32 i = 0; i < count; i++)
		{
			if (value[i].type != ELK_TYPE_BOOL)
				return client_fail(client, ELK_ERR_INVALID, "a coil takes a bool value");
			bits[i] = value[i].value.as_bool;
		}
		if (count == 1)
			return write_coil(client, unit, (uint16_t)modbus_id(target)->address, bits[0]);
		return write_coils(client, unit, (uint16_t)modbus_id(target)->address, (uint16_t)count, bits);
	}
	for (u32 i = 0; i < count; i++)
	{
		size_t used = (size_t)width;

		if (value[i].type != ((unsigned)target->type & ELK_TYPE_MASK))
			return client_fail(client, ELK_ERR_INVALID, "the value is not of the type of the target");
		result = elk_modbus_value_to_registers(&value[i], target->word_order, target->byte_order,
						    regs + i * (u32)width, &used);
		if (result != ELK_OK)
			return client_fail(client, result, "cannot encode the value (text longer than 2 * length bytes?)");
		if (count == 1)
			width = (int)used;
	}
	if (count * (u32)width == 1)
		return write_register(client, unit, (uint16_t)modbus_id(target)->address, regs[0]);
	return write_registers(client, unit, (uint16_t)modbus_id(target)->address,
					     (uint16_t)(count * (u32)width), regs);
}
