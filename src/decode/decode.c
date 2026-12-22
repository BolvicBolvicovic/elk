/**
 * @file
 * @brief Frame decoder: ADU (MBAP, RTU, ASCII) and PDU fields of every function code elk
 *        supports, as text or JSON.
 *
 * One walk produces both formats through a small writer. The direction of a PDU (request or
 * response) is found by decoding it both ways with the output muted and comparing the problems
 * each reading finds.
 */
#include "decode/decode.h"
#include "modbus/ascii.h"
#include "modbus/bytes.h"
#include "modbus/mbap.h"
#include "modbus/mei_canopen.h"
#include "modbus/pdu.h"
#include "modbus/rtu.h"
#include "util/mqtt_wire.h"
#include "vlib/macros.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct dec_t dec_t;
typedef struct cur_t cur_t;
typedef enum dir_t dir_t;
typedef struct canopen_error_name_t canopen_error_name_t;

#define DEC_DEPTH	12
#define DEC_MSGS	8
#define DEC_MAX_ITEMS	64

/** @brief The direction a PDU was decoded as. */
enum dir_t
{
	DIR_REQUEST,
	DIR_RESPONSE,
	DIR_UNKNOWN,	/**< a function code elk does not define: the payload stays raw */
	DIR_COUNT,
};

/** @brief The output writer, and the problems found while decoding one frame. */
struct dec_t
{
	char*	out;
	u32	cap;
	u32	len;
	bool	json;
	bool	mute;		/**< a trial decode: nothing is written, problems are only counted */
	bool	trunc;
	/** @brief The open containers: whether each is an array, and its member count. */
	struct
	{
		bool	arr;
		u32	n;
	}	stack[DEC_DEPTH];
	u32	depth;
	/** @brief The problems of the current frame, listed after its fields. */
	struct
	{
		bool	fatal;
		char	text[128];
	}	msgs[DEC_MSGS];
	u32	nmsg;
	u32	nfatal;		/**< structural problems of the current frame */
	u32	nwarn;		/**< semantic problems (values a server would refuse) */
	u32	dropped;
	bool	any_fatal;
	u32	base;		/**< frame offset of PDU byte 0 */
};

/** @brief A read position inside a byte range; `off` is the frame offset of p[0]. */
struct cur_t
{
	const u8*	p;
	u32		n;
	u32		pos;
	u32		off;
	bool		bad;
};

/* ---- writer ---- */

static void __attribute__((format(printf, 2, 3)))
put(dec_t* d, const char* fmt, ...)
{
	va_list	ap;
	int	n;
	u32	room;

	if (d->mute ||
	    d->trunc)
		return;
	room = d->cap - d->len;
	va_start(ap, fmt);
	n = vsnprintf(d->out + d->len, room, fmt, ap);
	va_end(ap);
	if (n < 0)
	{
		d->out[d->len] = '\0';
		d->trunc       = true;
	}
	else if ((u32)n >= room)
	{
		d->len   = d->cap - 1;
		d->trunc = true;
	}
	else
		d->len += (u32)n;
}

static inline void
indent(dec_t* d)
{
	for (u32 i = 0; i < d->depth; i++)
		put(d, "  ");
}

static void
jstr(dec_t* d, const char* s)
{
	put(d, "\"");
	for (; *s; s++)
	{
		u8 ch = (u8)*s;

		if (ch == '"' ||
		    ch == '\\')
			put(d, "\\%c", ch);
		else if (ch < 0x20 ||
			 ch > 0x7E)
			put(d, "\\u%04X", ch);
		else
			put(d, "%c", ch);
	}
	put(d, "\"");
}

/** @brief Starts a member: separator, indentation and the key (or the array index in text). */
static void
item(dec_t* d, const char* key)
{
	if (d->mute)
		return;
	if (d->json)
	{
		if (d->stack[d->depth].n++)
			put(d, ",");
		if (!d->stack[d->depth].arr)
			put(d, "\"%s\":", key);
		return;
	}
	indent(d);
	if (d->stack[d->depth].arr)
		put(d, "[%u]:", d->stack[d->depth].n++);
	else
		put(d, "%s:", key);
}

static void
w_open(dec_t* d, const char* key, bool arr)
{
	if (d->mute)
		return;
	item(d, key);
	put(d, d->json ? (arr ? "[" : "{") : "\n");
	if (d->depth + 1 < DEC_DEPTH)
		d->depth++;
	d->stack[d->depth].arr = arr;
	d->stack[d->depth].n   = 0;
}

static void
w_close(dec_t* d)
{
	if (d->mute)
		return;
	if (d->depth > 0)
		d->depth--;
	if (d->json)
		put(d, d->stack[d->depth + 1].arr ? "]" : "}");
}

static void
w_str(dec_t* d, const char* key, const char* s)
{
	if (d->mute)
		return;
	item(d, key);
	if (d->json)
		jstr(d, s);
	else
	{
		put(d, " ");
		for (; *s; s++)
			put(d, "%c", (u8)*s >= 0x20 && (u8)*s <= 0x7E ? *s : '.');
		put(d, "\n");
	}
}

static inline void
w_bool(dec_t* d, const char* key, bool v)
{
	if (d->mute)
		return;
	item(d, key);
	put(d, d->json ? "%s" : " %s\n", v ? "true" : "false");
}

/** @brief A number; `hex` digits of its hexadecimal form in text (0 = none); `name` follows it. */
static void
w_num(dec_t* d, const char* key, u64 v, u32 hex, const char* name)
{
	if (d->mute)
		return;
	item(d, key);
	if (d->json)
	{
		put(d, "%llu", (unsigned long long)v);
		if (name)
		{
			put(d, ",\"%s_name\":", key);
			jstr(d, name);
		}
		return;
	}
	put(d, " %llu", (unsigned long long)v);
	if (hex)
		put(d, " (0x%0*llX)", (int)hex, (unsigned long long)v);
	if (name)
		put(d, " %s", name);
	put(d, "\n");
}

static void
w_hex(dec_t* d, const char* key, const u8* p, u32 n)
{
	if (d->mute)
		return;
	item(d, key);
	put(d, d->json ? "\"" : " ");
	for (u32 i = 0; i < n; i++)
		put(d, d->json || i == 0 ? "%02X" : " %02X", p[i]);
	put(d, d->json ? "\"" : "\n");
}

/** @brief 16-bit big-endian values: decimal list (and their hex in text). */
static void
w_regs(dec_t* d, const char* key, const u8* p, u32 n)
{
	u32 count = n / 2;

	if (d->mute)
		return;
	item(d, key);
	put(d, d->json ? "[" : " ");
	for (u32 i = 0; i < count; i++)
	{
		if (i)
			put(d, d->json ? "," : " ");
		put(d, "%u", get_be16(p + 2 * i));
	}
	if (d->json)
		put(d, "]");
	else
	{
		put(d, count ? "  [hex" : "(none)");
		for (u32 i = 0; i < count; i++)
			put(d, " %04X", get_be16(p + 2 * i));
		put(d, count ? "]\n" : "\n");
	}
}

/** @brief The first `nbits` bits of `p`, bit 0 of byte 0 first (coil order). */
static void
w_bits(dec_t* d, const char* key, const u8* p, u32 nbits)
{
	if (d->mute)
		return;
	item(d, key);
	put(d, d->json ? "[" : " ");
	for (u32 i = 0; i < nbits; i++)
	{
		if (i)
			put(d, d->json ? "," : " ");
		put(d, "%u", (p[i / 8] >> (i % 8)) & 1);
	}
	put(d, d->json ? "]" : (nbits ? "\n" : "(none)\n"));
}

static void
w_listitem(dec_t* d, const char* s)
{
	if (d->mute)
		return;
	if (d->json)
	{
		if (d->stack[d->depth].n++)
			put(d, ",");
		jstr(d, s);
		return;
	}
	indent(d);
	put(d, "- %s\n", s);
}

/* ---- problems ---- */

static void __attribute__((format(printf, 3, 4)))
msg(dec_t* d, bool fatal, const char* fmt, ...)
{
	va_list	ap;

	if (fatal)
		d->nfatal++;
	else
		d->nwarn++;
	if (d->mute)
		return;
	if (d->nmsg >= DEC_MSGS)
	{
		d->dropped++;
		return;
	}
	va_start(ap, fmt);
	vsnprintf(d->msgs[d->nmsg].text, sizeof(d->msgs[d->nmsg].text), fmt, ap);
	va_end(ap);
	d->msgs[d->nmsg++].fatal = fatal;
}

/** @brief Writes `warnings`, `errors` and `ok` of the frame decoded so far, then starts over. */
static void
flush_msgs(dec_t* d)
{
	for (int fatal = 0; fatal < 2; fatal++)
	{
		bool any = false;

		for (u32 i = 0; i < d->nmsg; i++)
			any = any || d->msgs[i].fatal == (fatal != 0);
		if (!any)
			continue;
		w_open(d, fatal ? "errors" : "warnings", true);
		for (u32 i = 0; i < d->nmsg; i++)
		{
			if (d->msgs[i].fatal == (fatal != 0))
				w_listitem(d, d->msgs[i].text);
		}
		w_close(d);
	}
	if (d->dropped)
		w_num(d, "more_problems", d->dropped, 0, NULL);
	w_bool(d, "ok", d->nfatal == 0);
	d->any_fatal = d->any_fatal || d->nfatal != 0;
	d->nmsg      = 0;
	d->nfatal    = 0;
	d->nwarn     = 0;
	d->dropped   = 0;
}

/* ---- cursor ---- */

static inline u32
left(const cur_t* c)
{
	return c->n - c->pos;
}

static bool
need(dec_t* d, cur_t* c, u32 n, const char* what)
{
	if (c->bad)
		return false;
	if (left(c) >= n)
		return true;
	c->bad = true;
	msg(d, true, "truncated at byte %u: %s needs %u byte%s, %u left", c->off + c->pos, what, n,
	    n == 1 ? "" : "s", left(c));
	return false;
}

/** @brief Reads a big-endian number of `size` bytes (1, 2 or 4) and writes it; 0 when short. */
static u32
rd(dec_t* d, cur_t* c, const char* key, u32 size, bool hex, const char* name)
{
	u32 v = 0;

	if (!need(d, c, size, key))
		return 0;
	for (u32 i = 0; i < size; i++)
		v = (v << 8) | c->p[c->pos++];
	w_num(d, key, v, hex ? size * 2 : 0, name);
	return v;
}

/** @brief Takes up to `want` bytes; a shortfall is a problem and ends the cursor. */
static const u8*
grab(dec_t* d, cur_t* c, u32 want, u32* got, const char* what)
{
	const u8* p = c->p + c->pos;

	if (c->bad)
		want = 0;
	else if (want > left(c))
	{
		msg(d, true, "truncated at byte %u: %s announces %u bytes, %u left", c->off + c->pos, what,
		    want, left(c));
		want   = left(c);
		c->bad = true;
	}
	c->pos += want;
	*got    = want;
	return p;
}

/** @brief A cursor over the next `want` bytes of `c`. */
static cur_t
sub(dec_t* d, cur_t* c, u32 want, const char* what)
{
	cur_t		s;
	u32		off = c->off + c->pos;
	u32		got = 0;
	const u8*	p   = grab(d, c, want, &got, what);

	s = (cur_t){ .p = p, .n = got, .pos = 0, .off = off, .bad = false };
	return s;
}

/** @brief Reports bytes left over after the fields of `what`. */
static void
finish(dec_t* d, cur_t* c, const char* what)
{
	u32 n = left(c);

	if (c->bad ||
	    n == 0)
		return;
	msg(d, true, "%u unexpected trailing byte%s at byte %u after %s", n, n == 1 ? "" : "s",
	    c->off + c->pos, what);
	w_hex(d, "extra", c->p + c->pos, n);
	c->pos = c->n;
}

/* ---- names ---- */

static const char* const FC_NAMES[FC_ENCAPSULATED_INTERFACE_TRANSPORT + 1] = {
	[FC_READ_COILS]                       = "Read Coils",
	[FC_READ_DISCRETE_INPUTS]             = "Read Discrete Inputs",
	[FC_READ_HOLDING_REGISTERS]           = "Read Holding Registers",
	[FC_READ_INPUT_REGISTERS]             = "Read Input Registers",
	[FC_WRITE_SINGLE_COIL]                = "Write Single Coil",
	[FC_WRITE_SINGLE_REGISTER]            = "Write Single Register",
	[FC_READ_EXCEPTION_STATUS]            = "Read Exception Status",
	[FC_DIAGNOSTICS]                      = "Diagnostics",
	[FC_GET_COM_EVENT_COUNTER]            = "Get Comm Event Counter",
	[FC_GET_COM_EVENT_LOG]                = "Get Comm Event Log",
	[FC_WRITE_MULTIPLE_COILS]             = "Write Multiple Coils",
	[FC_WRITE_MULTIPLE_REGISTERS]         = "Write Multiple Registers",
	[FC_REPORT_SERVER_ID]                 = "Report Server ID",
	[FC_READ_FILE_RECORD]                 = "Read File Record",
	[FC_WRITE_FILE_RECORD]                = "Write File Record",
	[FC_MASK_WRITE_REGISTER]              = "Mask Write Register",
	[FC_READ_WRITE_MULTIPLE_REGISTERS]    = "Read/Write Multiple Registers",
	[FC_READ_FIFO_QUEUE]                  = "Read FIFO Queue",
	[FC_ENCAPSULATED_INTERFACE_TRANSPORT] = "Encapsulated Interface Transport",
};

static const char* const EXCEPTION_NAMES[EXC_GATEWAY_TARGET_FAILED + 1] = {
	[EXC_ILLEGAL_FUNCTION]         = "Illegal Function",
	[EXC_ILLEGAL_DATA_ADDRESS]     = "Illegal Data Address",
	[EXC_ILLEGAL_DATA_VALUE]       = "Illegal Data Value",
	[EXC_SLAVE_DEVICE_FAILURE]     = "Slave Device Failure",
	[EXC_ACKNOWLEDGE]              = "Acknowledge",
	[EXC_SLAVE_DEVICE_BUSY]        = "Slave Device Busy",
	[EXC_NEGATIVE_ACKNOWLEDGE]     = "Negative Acknowledge",
	[EXC_MEMORY_PARITY_ERROR]      = "Memory Parity Error",
	[0x09]                         = "reserved",
	[EXC_GATEWAY_PATH_UNAVAILABLE] = "Gateway Path Unavailable",
	[EXC_GATEWAY_TARGET_FAILED]    = "Gateway Target Device Failed to Respond",
};

static const char* const DIAG_NAMES[DIAG_SUB_CLEAR_OVERRUN_COUNTER_AND_FLAG + 1] = {
	[DIAG_SUB_RETURN_QUERY_DATA]                = "Return Query Data",
	[DIAG_SUB_RESTART_COMMUNICATIONS]           = "Restart Communications Option",
	[DIAG_SUB_READ_DIAGNOSTIC_REGISTER]         = "Return Diagnostic Register",
	[DIAG_SUB_CHANGE_ASCII_DELIMITER]           = "Change ASCII Input Delimiter",
	[DIAG_SUB_LISTEN_ONLY_MODE]                 = "Force Listen Only Mode",
	[DIAG_SUB_CLEAR_COUNTERS]                   = "Clear Counters and Diagnostic Register",
	[DIAG_SUB_RETURN_BUS_MESSAGE_COUNT]         = "Return Bus Message Count",
	[DIAG_SUB_RETURN_BUS_COMM_ERROR_COUNT]      = "Return Bus Communication Error Count",
	[DIAG_SUB_RETURN_BUS_EXCEPTION_ERROR_COUNT] = "Return Bus Exception Error Count",
	[DIAG_SUB_RETURN_SLAVE_MESSAGE_COUNT]       = "Return Server Message Count",
	[DIAG_SUB_RETURN_SLAVE_NO_RESPONSE_COUNT]   = "Return Server No Response Count",
	[DIAG_SUB_RETURN_SLAVE_NAK_COUNT]           = "Return Server NAK Count",
	[DIAG_SUB_RETURN_SLAVE_BUSY_COUNT]          = "Return Server Busy Count",
	[DIAG_SUB_RETURN_BUS_CHAR_OVERRUN_COUNT]    = "Return Bus Character Overrun Count",
	[DIAG_SUB_CLEAR_OVERRUN_COUNTER_AND_FLAG]   = "Clear Overrun Counter and Flag",
};

static const char* const MEI_NAMES[MEI_TYPE_READ_DEVICE_ID + 1] = {
	[MEI_TYPE_CANOPEN]        = "CANopen General Reference",
	[MEI_TYPE_READ_DEVICE_ID] = "Read Device Identification",
};

static const char* const OBJECT_NAMES[DEVICE_ID_STANDARD_COUNT] = {
	[DEVICE_ID_VENDOR_NAME]             = "VendorName",
	[DEVICE_ID_PRODUCT_CODE]            = "ProductCode",
	[DEVICE_ID_MAJOR_MINOR_REVISION]    = "MajorMinorRevision",
	[DEVICE_ID_VENDOR_URL]              = "VendorUrl",
	[DEVICE_ID_PRODUCT_NAME]            = "ProductName",
	[DEVICE_ID_MODEL_NAME]              = "ModelName",
	[DEVICE_ID_USER_APPLICATION_NAME]   = "UserApplicationName",
};

/** @brief Read Device Identification access codes. */
static const char* const READ_DEVICE_ID_CODES[5] = {
	[1] = "basic stream",
	[2] = "regular stream",
	[3] = "extended stream",
	[4] = "individual object",
};

/** @brief Read Device Identification conformity levels. */
static const char* const CONFORMITY_LEVELS[0x84] = {
	[0x01] = "basic, stream",
	[0x02] = "regular, stream",
	[0x03] = "extended, stream",
	[0x81] = "basic, stream and individual",
	[0x82] = "regular, stream and individual",
	[0x83] = "extended, stream and individual",
};

/** @brief One CANopen service error code and its text. */
struct canopen_error_name_t
{
	u32		code;
	const char*	name;
};

static const canopen_error_name_t CANOPEN_ERROR_NAMES[] = {
	{ CANOPEN_ERR_OBJECT_NOT_FOUND,      "object does not exist" },
	{ CANOPEN_ERR_INVALID_COUNT,         "invalid count or length" },
	{ CANOPEN_ERR_LENGTH_TOO_HIGH,       "length exceeds the object" },
	{ CANOPEN_ERR_ACCESS_REFUSED,        "access refused" },
	{ CANOPEN_ERR_RESPONSE_TOO_LARGE,    "response too large" },
	{ CANOPEN_ERR_SERVICE_NOT_SUPPORTED, "service not supported" },
};

/** @brief The two failure kinds of a CANopen extended exception. */
static const char* const CANOPEN_FAILURES[0xCF] = {
	[0xAE] = "unsupported option",
	[0xCE] = "service failure",
};

static const char* const DIR_NAMES[DIR_COUNT] = {
	[DIR_REQUEST]  = "request",
	[DIR_RESPONSE] = "response",
	[DIR_UNKNOWN]  = "unknown",
};

static const char* const FRAMING_NAMES[DECODE_FRAMING_ASCII + 1] = {
	[DECODE_FRAMING_MBAP]  = "mbap",
	[DECODE_FRAMING_RTU]   = "rtu",
	[DECODE_FRAMING_ASCII] = "ascii",
};

/** @brief Why the auto-detection picked a framing when exactly one validates. */
static const char* const FRAMING_REASONS[DECODE_FRAMING_ASCII + 1] = {
	[DECODE_FRAMING_MBAP]  = "protocol id is 0 and the length field matches",
	[DECODE_FRAMING_RTU]   = "the CRC matches",
	[DECODE_FRAMING_ASCII] = "starts with ':' and the LRC matches",
};

/** @brief `table[index]` of a sparse name table, or `fallback` when out of range or unnamed. */
#define NAME_OR(table, index, fallback) \
	((u32)(index) < ARRAY_COUNT(table) && (table)[index] ? (table)[index] : (fallback))

static inline const char*
fc_name(u8 fc)
{
	if ((fc >= 65 && fc <= 72) ||
	    (fc >= 100 && fc <= 110))
		return "user-defined";
	return NAME_OR(FC_NAMES, fc, "unknown");
}

static inline const char*
object_name(u8 id)
{
	return NAME_OR(OBJECT_NAMES, id, id >= 0x80 ? "private" : "reserved");
}

static inline const char*
event_name(u8 event)
{
	switch (event)
	{
	case 0x00: { return "communications restart"; } break;
	case 0x04: { return "entered listen only mode"; } break;
	default:
	{
		if (event & BIT7)
			return "receive event";
		if (event & BIT6)
			return "send event";
		return "unknown";
	} break;
	}
}

/* ---- PDU: requests ---- */

static void
req_read(dec_t* d, cur_t* c, u32 max)
{
	u32 quantity;

	rd(d, c, "address", 2, true, NULL);
	quantity = rd(d, c, "quantity", 2, false, NULL);
	if (!c->bad &&
	    (quantity == 0 || quantity > max))
		msg(d, false, "quantity %u is outside 1..%u (a server answers exception 03)", quantity, max);
}

/** @brief FC 14/15 sub-requests; FC 15 carries the record data (and its response repeats them). */
static void
file_records(dec_t* d, cur_t* c, bool write, const char* key)
{
	u32	byte_count = rd(d, c, "byte_count", 1, false, NULL);
	cur_t	s;
	u32	i = 0;

	if (c->bad)
		return;
	s = sub(d, c, byte_count, "the sub-requests");
	w_open(d, key, true);
	while (!s.bad &&
	       left(&s) > 0 &&
	       i < DEC_MAX_ITEMS)
	{
		u32 type;
		u32 length;

		w_open(d, NULL, false);
		type = rd(d, &s, "reference_type", 1, true, NULL);
		rd(d, &s, "file_number", 2, false, NULL);
		rd(d, &s, "record_number", 2, false, NULL);
		length = rd(d, &s, "record_length", 2, false, NULL);
		if (!s.bad &&
		    type != 6)
			msg(d, false, "reference type %u is not 6", type);
		if (write &&
		    !s.bad)
		{
			u32		got;
			const u8*	data = grab(d, &s, length * 2, &got, "the record data");

			w_regs(d, "data", data, got);
		}
		w_close(d);
		i++;
	}
	w_close(d);
	finish(d, &s, "the sub-requests");
	if (!c->bad &&
	    (byte_count < (write ? 9u : 7u) || byte_count > 245))
		msg(d, false, "byte count %u is outside %u..245", byte_count, write ? 9u : 7u);
}

/** @brief The CANopen fields after `2B 0D`; requests and responses differ in the options. */
static void
canopen(dec_t* d, cur_t* c, bool response)
{
	u32	control = rd(d, c, "control", 1, true, NULL);
	bool	write   = (control & CANOPEN_CTRL_ACCESS) != 0;
	u32	reserved;
	u32	count;

	if (c->bad)
		return;
	w_str(d, "access", write ? "write (download)" : "read (upload)");
	if (!response &&
	    (control & CANOPEN_CTRL_EXTENDED_CTRL))
		rd(d, c, "extended_control", 1, true, NULL);
	reserved = rd(d, c, "reserved", 1, true, NULL);
	if (!c->bad &&
	    reserved != 0)
		msg(d, false, "the reserved byte is %u, not 0", reserved);
	if (!response &&
	    (control & CANOPEN_CTRL_COUNTER))
		rd(d, c, "counter", 1, true, NULL);
	if (control & CANOPEN_CTRL_NETWORK_ID)
		rd(d, c, "network_id", 1, false, NULL);
	if (!response &&
	    (control & CANOPEN_CTRL_ENCODED_DATA))
		rd(d, c, "data_type", 1, true, NULL);
	rd(d, c, "node", 1, false, NULL);
	rd(d, c, "index", 2, true, NULL);
	rd(d, c, "subindex", 1, false, NULL);
	rd(d, c, "start", 2, false, NULL);
	count = rd(d, c, "count", 2, false, NULL);
	if (c->bad)
		return;
	if (left(c) > 0)
	{
		w_hex(d, "data", c->p + c->pos, left(c));
		if (!response &&
		    !write)
			msg(d, true, "%u unexpected trailing byte%s after the read request", left(c),
			    left(c) == 1 ? "" : "s");
		else if (response &&
			 write)
			msg(d, true, "a write response carries no data");
		else if (response &&
			 left(c) != count)
			msg(d, false, "count is %u but %u data bytes follow", count, left(c));
		else if (!response &&
			 !(control & CANOPEN_CTRL_ENCODED_DATA) &&
			 left(c) != count)
			msg(d, false, "count is %u but %u data bytes follow", count, left(c));
		c->pos = c->n;
	}
	else if (response &&
		 !write &&
		 count != 0)
		msg(d, false, "count is %u but no data follows", count);
	else if (!response &&
		 write &&
		 count != 0)
		msg(d, false, "count is %u but no data follows", count);
}

static void
read_device_id(dec_t* d, cur_t* c, bool response)
{
	u32 code;

	if (!need(d, c, 1, "read_device_id_code"))
		return;
	code = c->p[c->pos];
	rd(d, c, "read_device_id_code", 1, true, NAME_OR(READ_DEVICE_ID_CODES, code, "unknown"));
	if (!response)
	{
		u32 id = rd(d, c, "object_id", 1, true, NULL);

		if (!c->bad)
			w_str(d, "object_name", object_name((u8)id));
		return;
	}
	{
		u32	level = c->pos < c->n ? c->p[c->pos] : 0;
		u32	more;
		u32	count;

		rd(d, c, "conformity_level", 1, true, NAME_OR(CONFORMITY_LEVELS, level, "unknown"));
		more = rd(d, c, "more_follows", 1, true, NULL);
		rd(d, c, "next_object_id", 1, true, NULL);
		count = rd(d, c, "number_of_objects", 1, false, NULL);
		if (c->bad)
			return;
		if (more != 0x00 &&
		    more != 0xFF)
			msg(d, false, "more_follows is 0x%02X, not 00 or FF", more);
		w_open(d, "objects", true);
		for (u32 i = 0; i < count && !c->bad; i++)
		{
			u32		length;
			u32		got;
			const u8*	value;
			char		text[256];

			w_open(d, NULL, false);
			rd(d, c, "id", 1, true, object_name((u8)(c->pos < c->n ? c->p[c->pos] : 0)));
			length = rd(d, c, "length", 1, false, NULL);
			if (!c->bad)
			{
				value = grab(d, c, length, &got, "the object value");
				for (u32 k = 0; k < got; k++)
					text[k] = (char)value[k];
				text[got] = '\0';
				w_str(d, "value", text);
			}
			w_close(d);
		}
		w_close(d);
	}
}

static void
decode_request(dec_t* d, cur_t* c, u8 fc)
{
	switch (fc)
	{
	case FC_READ_COILS:
	case FC_READ_DISCRETE_INPUTS: { req_read(d, c, MB_MAX_READ_BITS); } break;
	case FC_READ_HOLDING_REGISTERS:
	case FC_READ_INPUT_REGISTERS: { req_read(d, c, MB_MAX_READ_REGISTERS); } break;
	case FC_WRITE_SINGLE_COIL:
	{
		u32 value;

		rd(d, c, "address", 2, true, NULL);
		value = rd(d, c, "value", 2, true,
			   c->pos + 2 <= c->n ? (get_be16(c->p + c->pos) == 0xFF00 ? "ON" :
				get_be16(c->p + c->pos) == 0 ? "OFF" : "invalid") : NULL);
		if (!c->bad &&
		    value != 0xFF00 &&
		    value != 0)
			msg(d, false, "coil value 0x%04X is neither FF00 nor 0000", value);
	} break;
	case FC_WRITE_SINGLE_REGISTER:
	{
		rd(d, c, "address", 2, true, NULL);
		rd(d, c, "value", 2, true, NULL);
	} break;
	case FC_READ_EXCEPTION_STATUS:
	case FC_GET_COM_EVENT_COUNTER:
	case FC_GET_COM_EVENT_LOG:
	case FC_REPORT_SERVER_ID: {} break;
	case FC_DIAGNOSTICS:
	{
		u32 sf = rd(d, c, "sub_function", 2, true, NULL);

		if (c->bad)
			break;
		w_str(d, "sub_function_text", NAME_OR(DIAG_NAMES, sf, "unknown"));
		rd(d, c, "data", 2, true,
		   sf == DIAG_SUB_RESTART_COMMUNICATIONS && c->pos + 2 <= c->n &&
		   get_be16(c->p + c->pos) == 0xFF00 ? "clear the event log" : NULL);
	} break;
	case FC_WRITE_MULTIPLE_COILS:
	{
		u32		quantity;
		u32		byte_count;
		u32		got;
		const u8*	data;

		rd(d, c, "address", 2, true, NULL);
		quantity   = rd(d, c, "quantity", 2, false, NULL);
		byte_count = rd(d, c, "byte_count", 1, false, NULL);
		if (c->bad)
			break;
		data = grab(d, c, byte_count, &got, "the coil data");
		w_hex(d, "data", data, got);
		w_bits(d, "coils", data, quantity < got * 8 ? quantity : got * 8);
		if (quantity == 0 ||
		    quantity > MB_MAX_WRITE_BITS)
			msg(d, false, "quantity %u is outside 1..%u", quantity, MB_MAX_WRITE_BITS);
		else if (byte_count != (quantity + 7) / 8)
			msg(d, false, "byte count %u does not match quantity %u (%u expected)", byte_count,
			    quantity, (quantity + 7) / 8);
	} break;
	case FC_WRITE_MULTIPLE_REGISTERS:
	{
		u32		quantity;
		u32		byte_count;
		u32		got;
		const u8*	data;

		rd(d, c, "address", 2, true, NULL);
		quantity   = rd(d, c, "quantity", 2, false, NULL);
		byte_count = rd(d, c, "byte_count", 1, false, NULL);
		if (c->bad)
			break;
		data = grab(d, c, byte_count, &got, "the register data");
		w_regs(d, "values", data, got);
		if (quantity == 0 ||
		    quantity > MB_MAX_WRITE_REGISTERS)
			msg(d, false, "quantity %u is outside 1..%u", quantity, MB_MAX_WRITE_REGISTERS);
		else if (byte_count != quantity * 2)
			msg(d, false, "byte count %u does not match quantity %u (%u expected)", byte_count,
			    quantity, quantity * 2);
	} break;
	case FC_READ_FILE_RECORD: { file_records(d, c, false, "sub_requests"); } break;
	case FC_WRITE_FILE_RECORD: { file_records(d, c, true, "sub_requests"); } break;
	case FC_MASK_WRITE_REGISTER:
	{
		rd(d, c, "address", 2, true, NULL);
		rd(d, c, "and_mask", 2, true, NULL);
		rd(d, c, "or_mask", 2, true, NULL);
	} break;
	case FC_READ_WRITE_MULTIPLE_REGISTERS:
	{
		u32		read_quantity;
		u32		write_quantity;
		u32		byte_count;
		u32		got;
		const u8*	data;

		rd(d, c, "read_address", 2, true, NULL);
		read_quantity = rd(d, c, "read_quantity", 2, false, NULL);
		rd(d, c, "write_address", 2, true, NULL);
		write_quantity = rd(d, c, "write_quantity", 2, false, NULL);
		byte_count     = rd(d, c, "write_byte_count", 1, false, NULL);
		if (c->bad)
			break;
		data = grab(d, c, byte_count, &got, "the register data");
		w_regs(d, "values", data, got);
		if (read_quantity == 0 ||
		    read_quantity > MB_MAX_READ_REGISTERS ||
		    write_quantity == 0 ||
		    write_quantity > 121 ||
		    byte_count != write_quantity * 2)
			msg(d, false, "quantities %u/%u or byte count %u are out of range", read_quantity,
			    write_quantity, byte_count);
	} break;
	case FC_READ_FIFO_QUEUE: { rd(d, c, "fifo_address", 2, true, NULL); } break;
	case FC_ENCAPSULATED_INTERFACE_TRANSPORT:
	{
		u32 mei;

		if (!need(d, c, 1, "mei_type"))
			break;
		mei = rd(d, c, "mei_type", 1, true, NAME_OR(MEI_NAMES, c->p[c->pos], "unknown"));
		switch (mei)
		{
		case MEI_TYPE_READ_DEVICE_ID: { read_device_id(d, c, false); } break;
		case MEI_TYPE_CANOPEN: { canopen(d, c, false); } break;
		default:
		{
			if (left(c) > 0)
			{
				w_hex(d, "data", c->p + c->pos, left(c));
				c->pos = c->n;
				msg(d, false, "MEI type 0x%02X is not supported", mei);
			}
		} break;
		}
	} break;
	default:
	{
		if (left(c) > 0)
		{
			w_hex(d, "data", c->p + c->pos, left(c));
			c->pos = c->n;
		}
	} break;
	}
	finish(d, c, "the request");
}

/* ---- PDU: responses ---- */

static void
resp_bit_data(dec_t* d, cur_t* c)
{
	u32		byte_count = rd(d, c, "byte_count", 1, false, NULL);
	u32		got;
	const u8*	data;

	if (c->bad)
		return;
	data = grab(d, c, byte_count, &got, "the coil data");
	w_hex(d, "data", data, got);
	w_bits(d, "bits", data, got * 8);
	if (byte_count == 0)
		msg(d, false, "byte count is 0");
}

static void
resp_register_data(dec_t* d, cur_t* c, const char* key)
{
	u32		byte_count = rd(d, c, "byte_count", 1, false, NULL);
	u32		got;
	const u8*	data;

	if (c->bad)
		return;
	data = grab(d, c, byte_count, &got, "the register data");
	w_regs(d, key, data, got);
	if (byte_count == 0 ||
	    byte_count % 2 != 0)
		msg(d, false, "byte count %u is not a positive even number", byte_count);
}

static void
decode_response(dec_t* d, cur_t* c, u8 fc)
{
	switch (fc)
	{
	case FC_READ_COILS:
	case FC_READ_DISCRETE_INPUTS: { resp_bit_data(d, c); } break;
	case FC_READ_HOLDING_REGISTERS:
	case FC_READ_INPUT_REGISTERS: { resp_register_data(d, c, "values"); } break;
	case FC_WRITE_SINGLE_COIL:
	case FC_WRITE_SINGLE_REGISTER:
	{
		rd(d, c, "address", 2, true, NULL);
		rd(d, c, "value", 2, true, NULL);
	} break;
	case FC_READ_EXCEPTION_STATUS: { rd(d, c, "output_data", 1, true, NULL); } break;
	case FC_DIAGNOSTICS:
	{
		u32 sf = rd(d, c, "sub_function", 2, true, NULL);

		if (c->bad)
			break;
		w_str(d, "sub_function_text", NAME_OR(DIAG_NAMES, sf, "unknown"));
		rd(d, c, "data", 2, true, NULL);
	} break;
	case FC_GET_COM_EVENT_COUNTER:
	{
		rd(d, c, "status", 2, true, c->pos + 2 <= c->n ?
		   (get_be16(c->p + c->pos) == 0xFFFF ? "busy" :
		    get_be16(c->p + c->pos) == 0 ? "ready" : "unknown") : NULL);
		rd(d, c, "event_count", 2, false, NULL);
	} break;
	case FC_GET_COM_EVENT_LOG:
	{
		u32	byte_count = rd(d, c, "byte_count", 1, false, NULL);
		cur_t	s;

		if (c->bad)
			break;
		s = sub(d, c, byte_count, "the event log");
		rd(d, &s, "status", 2, true, s.pos + 2 <= s.n ?
		   (get_be16(s.p + s.pos) == 0xFFFF ? "busy" :
		    get_be16(s.p + s.pos) == 0 ? "ready" : "unknown") : NULL);
		rd(d, &s, "event_count", 2, false, NULL);
		rd(d, &s, "message_count", 2, false, NULL);
		if (!s.bad)
		{
			u32 i = 0;

			w_open(d, "events", true);
			while (left(&s) > 0 &&
			       i < DEC_MAX_ITEMS)
			{
				w_open(d, NULL, false);
				rd(d, &s, "event", 1, true, event_name(s.p[s.pos]));
				w_close(d);
				i++;
			}
			w_close(d);
			if (byte_count > 64 + 6)
				msg(d, false, "more than 64 events");
		}
		finish(d, &s, "the event log");
	} break;
	case FC_WRITE_MULTIPLE_COILS:
	case FC_WRITE_MULTIPLE_REGISTERS:
	{
		rd(d, c, "address", 2, true, NULL);
		rd(d, c, "quantity", 2, false, NULL);
	} break;
	case FC_REPORT_SERVER_ID:
	{
		u32	byte_count = rd(d, c, "byte_count", 1, false, NULL);
		cur_t	s;

		if (c->bad)
			break;
		s = sub(d, c, byte_count, "the server id data");
		rd(d, &s, "server_id", 1, true, NULL);
		rd(d, &s, "run_indicator", 1, true, s.pos < s.n ?
		   (s.p[s.pos] == 0xFF ? "ON" : s.p[s.pos] == 0 ? "OFF" : "unknown") : NULL);
		if (!s.bad &&
		    left(&s) > 0)
		{
			w_hex(d, "additional_data", s.p + s.pos, left(&s));
			s.pos = s.n;
		}
	} break;
	case FC_READ_FILE_RECORD:
	{
		u32	data_length = rd(d, c, "data_length", 1, false, NULL);
		cur_t	s;
		u32	i = 0;

		if (c->bad)
			break;
		s = sub(d, c, data_length, "the sub-responses");
		w_open(d, "sub_responses", true);
		while (!s.bad &&
		       left(&s) > 0 &&
		       i < DEC_MAX_ITEMS)
		{
			u32 length;

			w_open(d, NULL, false);
			length = rd(d, &s, "file_response_length", 1, false, NULL);
			if (length == 0)
				msg(d, true, "file response length is 0");
			else if (!s.bad)
			{
				u32		got;
				u32		type = rd(d, &s, "reference_type", 1, true, NULL);
				const u8*	data;

				data = grab(d, &s, length - 1, &got, "the record data");
				w_regs(d, "data", data, got);
				if (type != 6)
					msg(d, false, "reference type %u is not 6", type);
				if (length % 2 == 0)
					msg(d, false, "record data of %u bytes is not whole registers",
					    length - 1);
			}
			w_close(d);
			i++;
		}
		w_close(d);
		finish(d, &s, "the sub-responses");
	} break;
	case FC_WRITE_FILE_RECORD: { file_records(d, c, true, "sub_responses"); } break;
	case FC_MASK_WRITE_REGISTER:
	{
		rd(d, c, "address", 2, true, NULL);
		rd(d, c, "and_mask", 2, true, NULL);
		rd(d, c, "or_mask", 2, true, NULL);
	} break;
	case FC_READ_WRITE_MULTIPLE_REGISTERS: { resp_register_data(d, c, "values"); } break;
	case FC_READ_FIFO_QUEUE:
	{
		u32	byte_count = rd(d, c, "byte_count", 2, false, NULL);
		cur_t	s;
		u32	count;

		if (c->bad)
			break;
		s     = sub(d, c, byte_count, "the FIFO data");
		count = rd(d, &s, "fifo_count", 2, false, NULL);
		if (!s.bad)
		{
			u32		got;
			const u8*	data = grab(d, &s, left(&s), &got, "the FIFO values");

			w_regs(d, "values", data, got);
			if (byte_count != 2 + count * 2 ||
			    count > 31)
				msg(d, false, "FIFO count %u does not match byte count %u (31 values at most)",
				    count, byte_count);
		}
	} break;
	case FC_ENCAPSULATED_INTERFACE_TRANSPORT:
	{
		u32 mei;

		if (!need(d, c, 1, "mei_type"))
			break;
		mei = rd(d, c, "mei_type", 1, true, NAME_OR(MEI_NAMES, c->p[c->pos], "unknown"));
		switch (mei)
		{
		case MEI_TYPE_READ_DEVICE_ID: { read_device_id(d, c, true); } break;
		case MEI_TYPE_CANOPEN: { canopen(d, c, true); } break;
		default:
		{
			if (left(c) > 0)
			{
				w_hex(d, "data", c->p + c->pos, left(c));
				c->pos = c->n;
				msg(d, false, "MEI type 0x%02X is not supported", mei);
			}
		} break;
		}
	} break;
	default:
	{
		if (left(c) > 0)
		{
			w_hex(d, "data", c->p + c->pos, left(c));
			c->pos = c->n;
		}
	} break;
	}
	finish(d, c, "the response");
}

/** @brief `AB FF len 0D AE|CE payload`, the CANopen failure; `c` is just after the function code. */
static void
canopen_failure(dec_t* d, cur_t* c)
{
	u32	length;
	cur_t	s;
	u32	failure;

	rd(d, c, "marker", 1, true, "extended failure");
	length = rd(d, c, "length", 2, false, NULL);
	if (c->bad)
		return;
	s = sub(d, c, length, "the failure");
	rd(d, &s, "mei_type", 1, true, s.pos < s.n ? NAME_OR(MEI_NAMES, s.p[s.pos], "unknown") : NULL);
	failure = rd(d, &s, "failure", 1, true, s.pos < s.n ? NAME_OR(CANOPEN_FAILURES, s.p[s.pos], "unknown") : NULL);
	if (s.bad)
		return;
	switch (failure)
	{
	case 0xAE: { rd(d, &s, "supported_control", 1, true, NULL); } break;
	case 0xCE:
	{
		u32		code = 0;
		const char*	name = NULL;

		if (!need(d, &s, 4, "error_code"))
			break;
		code = (u32)s.p[s.pos] |
		       ((u32)s.p[s.pos + 1] << 8) |
		       ((u32)s.p[s.pos + 2] << 16) |
		       ((u32)s.p[s.pos + 3] << 24);
		s.pos += 4;
		for (u32 i = 0; i < ARRAY_COUNT(CANOPEN_ERROR_NAMES); i++)
		{
			if (CANOPEN_ERROR_NAMES[i].code == code)
				name = CANOPEN_ERROR_NAMES[i].name;
		}
		w_num(d, "error_code", code, 8, name);
	} break;
	default: {} break;
	}
	finish(d, &s, "the failure");
}

/** @brief Decodes `pdu` as `dir` and writes its fields into the open object. */
static void
decode_pdu(dec_t* d, const u8* pdu, u32 len, dir_t dir, const char* reason)
{
	cur_t	c = { .p = pdu, .n = len, .pos = 0, .off = d->base, .bad = false };
	u8	fc;
	bool	exception;
	u8	base;

	if (len == 0)
	{
		msg(d, true, "empty PDU: no function code");
		return;
	}
	fc        = pdu[0];
	exception = dir == DIR_RESPONSE &&
		    (fc & 0x80) != 0;
	base      = exception ? (u8)(fc & 0x7F) : fc;
	c.pos     = 1;
	w_num(d, "function", base, 2, fc_name(base));
	w_str(d, "direction", NAME_OR(DIR_NAMES, dir, "unknown"));
	if (reason)
		w_str(d, "direction_reason", reason);
	if (exception)
	{
		if (fc == (FC_ENCAPSULATED_INTERFACE_TRANSPORT | 0x80) &&
		    len > 1 &&
		    pdu[1] == 0xFF)
			canopen_failure(d, &c);
		else
			rd(d, &c, "exception", 1, true, c.pos < c.n ? NAME_OR(EXCEPTION_NAMES, c.p[c.pos], "unknown") : NULL);
		finish(d, &c, "the exception");
		return;
	}
	switch (dir)
	{
	case DIR_REQUEST: { decode_request(d, &c, fc); } break;
	case DIR_RESPONSE: { decode_response(d, &c, fc); } break;
	default:
	{
		if (left(&c) > 0)
			w_hex(d, "data", c.p + c.pos, left(&c));
	} break;
	}
}

/** @brief Problem level of reading `pdu` as `dir`: 0 clean, 1 refused values, 2 structural. */
static u32
trial(dec_t* d, const u8* pdu, u32 len, dir_t dir)
{
	u32 fatal = d->nfatal;
	u32 warn  = d->nwarn;
	u32 tier;

	d->mute = true;
	decode_pdu(d, pdu, len, dir, NULL);
	d->mute = false;
	tier    = d->nfatal > fatal ? 2 : (d->nwarn > warn ? 1 : 0);
	d->nfatal = fatal;
	d->nwarn  = warn;
	return tier;
}

static dir_t
pick_direction(dec_t* d, const u8* pdu, u32 len, decode_direction_t want, const char** reason)
{
	u8	fc;
	u32	request;
	u32	response;

	*reason = NULL;
	switch (want)
	{
	case DECODE_DIRECTION_REQUEST: { return DIR_REQUEST; } break;
	case DECODE_DIRECTION_RESPONSE: { return DIR_RESPONSE; } break;
	default: {} break;
	}
	if (len == 0)
		return DIR_REQUEST;
	fc = pdu[0];
	if (fc & 0x80)
	{
		*reason = "the exception bit of the function code is set";
		return DIR_RESPONSE;
	}
	if (!modbus_fc_is_builtin(fc))
	{
		*reason = "function code is not defined by elk, so the payload stays raw";
		return DIR_UNKNOWN;
	}
	request  = trial(d, pdu, len, DIR_REQUEST);
	response = trial(d, pdu, len, DIR_RESPONSE);
	if (request == 0 &&
	    response == 0)
	{
		*reason = "length and fields fit both a request and a response; assumed request";
		return DIR_REQUEST;
	}
	if (request != response)
	{
		*reason = request < response ?
			  "length and fields fit the request layout, not the response layout" :
			  "length and byte count fit the response layout, not the request layout";
		return request < response ? DIR_REQUEST : DIR_RESPONSE;
	}
	if (len >= 2 &&
	    pdu[1] == len - 2 &&
	    (fc == FC_READ_COILS ||
	     fc == FC_READ_DISCRETE_INPUTS ||
	     fc == FC_READ_HOLDING_REGISTERS ||
	     fc == FC_READ_INPUT_REGISTERS ||
	     fc == FC_READ_WRITE_MULTIPLE_REGISTERS))
	{
		*reason = "neither layout fits cleanly; the byte count matches the length, assumed response";
		return DIR_RESPONSE;
	}
	*reason = "neither layout fits cleanly; assumed request";
	return DIR_REQUEST;
}

static void
emit_pdu(dec_t* d, const u8* pdu, u32 len, decode_direction_t want)
{
	const char*	reason;
	dir_t		dir = pick_direction(d, pdu, len, want, &reason);

	w_open(d, "pdu", false);
	decode_pdu(d, pdu, len, dir, reason);
	w_close(d);
}

/* ---- ADUs ---- */

static void
emit_mbap(dec_t* d, const u8* data, u32 size, decode_direction_t want)
{
	cur_t	c = { .p = data, .n = size, .pos = 0, .off = 0, .bad = false };
	u32	protocol;
	u32	length;
	u32	pdu_len;

	w_open(d, "adu", false);
	rd(d, &c, "transaction", 2, true, NULL);
	protocol = rd(d, &c, "protocol", 2, true, NULL);
	length   = rd(d, &c, "length", 2, false, NULL);
	rd(d, &c, "unit", 1, false, NULL);
	w_close(d);
	if (c.bad)
		return;
	if (protocol != 0)
		msg(d, true, "protocol id is 0x%04X, Modbus uses 0", protocol);
	pdu_len = length > 0 ? length - 1 : 0;
	if (pdu_len != size - 7)
		msg(d, true, "the length field says %u byte%s follow it, the frame has %u", length,
		    length == 1 ? "" : "s", size - 6);
	if (pdu_len > size - 7)
		pdu_len = size - 7;
	d->base = 7;
	emit_pdu(d, data + 7, pdu_len, want);
}

static void
emit_rtu(dec_t* d, const u8* data, u32 size, decode_direction_t want)
{
	u32	got;
	u32	expected;

	w_open(d, "adu", false);
	if (size >= 1)
		w_num(d, "address", data[0], 2, data[0] == 0 ? "broadcast" : NULL);
	if (size < 4)
	{
		msg(d, true, "an RTU frame needs an address, a function code and a CRC (4 bytes), got %u", size);
		if (size > 1)
			w_hex(d, "data", data + 1, size - 1);
		w_close(d);
		return;
	}
	got      = (u32)data[size - 2] | ((u32)data[size - 1] << 8);
	expected = modbus_crc16(data, size - 2);
	w_num(d, "crc", got, 4, NULL);
	w_bool(d, "crc_ok", got == expected);
	if (got != expected)
	{
		w_num(d, "crc_expected", expected, 4, NULL);
		msg(d, true, "CRC mismatch: the frame has 0x%04X, the data gives 0x%04X", got, expected);
	}
	w_close(d);
	d->base = 1;
	emit_pdu(d, data + 1, size - 3, want);
}

static inline int
hex_digit(u8 ch)
{
	switch (ch)
	{
	case '0' ... '9': { return ch - '0'; } break;
	case 'A' ... 'F': { return ch - 'A' + 10; } break;
	case 'a' ... 'f': { return ch - 'a' + 10; } break;
	default: { return -1; } break;
	}
}

static void
emit_ascii(dec_t* d, const u8* data, u32 size, decode_direction_t want)
{
	u8	bin[256];
	u32	n = 0;
	u32	end;
	u32	i = 1;
	bool	hex_ok = true;

	w_open(d, "adu", false);
	if (size == 0 ||
	    data[0] != ':')
	{
		msg(d, true, "an ASCII frame starts with ':'");
		w_close(d);
		return;
	}
	end = size;
	if (size >= 3 &&
	    data[size - 2] == '\r' &&
	    data[size - 1] == '\n')
		end = size - 2;
	else
	{
		msg(d, true, "the frame does not end with CR LF");
		while (end > 1 &&
		       (data[end - 1] == '\r' || data[end - 1] == '\n'))
			end--;
	}
	while (i + 1 < end &&
	       n < sizeof(bin))
	{
		int hi = hex_digit(data[i]);
		int lo = hex_digit(data[i + 1]);

		if (hi < 0 ||
		    lo < 0)
		{
			msg(d, true, "invalid hex digit at character %u", hi < 0 ? i : i + 1);
			hex_ok = false;
			break;
		}
		bin[n++] = (u8)((hi << 4) | lo);
		i += 2;
	}
	if (hex_ok &&
	    i < end)
		msg(d, true, i + 1 == end ? "odd number of hex digits" : "the frame is longer than 255 bytes");
	if (n >= 1)
		w_num(d, "address", bin[0], 2, bin[0] == 0 ? "broadcast" : NULL);
	if (!hex_ok ||
	    n < 3)
	{
		if (hex_ok)
			msg(d, true, "an ASCII frame needs an address, a function code and an LRC (3 bytes), got %u", n);
		w_close(d);
		return;
	}
	{
		u32 expected = modbus_ascii_lrc(bin, n - 1);

		w_num(d, "lrc", bin[n - 1], 2, NULL);
		w_bool(d, "lrc_ok", bin[n - 1] == expected);
		if (bin[n - 1] != expected)
		{
			w_num(d, "lrc_expected", expected, 2, NULL);
			msg(d, true, "LRC mismatch: the frame has 0x%02X, the data gives 0x%02X", bin[n - 1], expected);
		}
	}
	w_close(d);
	d->base = 1;
	emit_pdu(d, bin + 1, n - 2, want);
}

/* ---- framing detection ---- */

static bool
fits_mbap(const u8* p, u32 n)
{
	mbap_header_t h;

	if (n < MBAP_HEADER_SIZE + 1)
		return false;
	mbap_decode(p, &h);
	return mbap_is_valid(&h) &&
	       mbap_frame_size(&h) == n;
}

static inline bool
fits_rtu(const u8* p, u32 n)
{
	u8		addr;
	const u8*	pdu;
	u32		pdu_len;

	return modbus_rtu_decode(p, n, &addr, &pdu, &pdu_len);
}

static inline bool
fits_ascii(const u8* p, u32 n)
{
	u8		out[MODBUS_MAX_PDU + 2];
	u8		addr;
	const u8*	pdu;
	u32		pdu_len;

	return modbus_ascii_decode(p, n, out, &addr, &pdu, &pdu_len);
}

/** @brief Writes `bytes`, `framing` and the ADU and PDU of `data` as `framing`. */
static void
emit_frame(dec_t* d, const u8* data, u32 size, decode_framing_t framing, const char* framing_reason,
	   decode_direction_t want)
{
	w_num(d, "bytes", size, 0, NULL);
	w_str(d, "framing", NAME_OR(FRAMING_NAMES, framing, "ascii"));
	if (framing_reason)
		w_str(d, "framing_reason", framing_reason);
	d->base = 0;
	switch (framing)
	{
	case DECODE_FRAMING_MBAP:
	{
		if (size < MBAP_HEADER_SIZE)
		{
			cur_t c = { .p = data, .n = size, .pos = 0, .off = 0, .bad = false };

			w_open(d, "adu", false);
			rd(d, &c, "transaction", 2, true, NULL);
			rd(d, &c, "protocol", 2, true, NULL);
			rd(d, &c, "length", 2, true, NULL);
			rd(d, &c, "unit", 1, false, NULL);
			w_close(d);
		}
		else
			emit_mbap(d, data, size, want);
	} break;
	case DECODE_FRAMING_RTU: { emit_rtu(d, data, size, want); } break;
	default: { emit_ascii(d, data, size, want); } break;
	}
	flush_msgs(d);
}

/* ---- MQTT ---- */

static const char* const MQTT_TYPE_NAMES[16] = {
	[1]  = "CONNECT",
	[2]  = "CONNACK",
	[3]  = "PUBLISH",
	[4]  = "PUBACK",
	[5]  = "PUBREC",
	[6]  = "PUBREL",
	[7]  = "PUBCOMP",
	[8]  = "SUBSCRIBE",
	[9]  = "SUBACK",
	[10] = "UNSUBSCRIBE",
	[11] = "UNSUBACK",
	[12] = "PINGREQ",
	[13] = "PINGRESP",
	[14] = "DISCONNECT",
};

/** @brief A length-delimited string of a packet as a member; bytes outside ASCII print escaped or as '.'. */
static void
w_text(dec_t* d, const char* key, const u8* p, u32 n)
{
	char text[DECODE_MAX_FRAME + 1];

	if (n > DECODE_MAX_FRAME)
		n = DECODE_MAX_FRAME;
	memcpy(text, p, n);
	text[n] = '\0';
	w_str(d, key, text);
}

static void
mqtt_connect(dec_t* d, u8 first, const u8* body, u32 len)
{
	mqtt_connect_t c;

	if (!mqtt_parse_connect(first, body, len, &c))
	{
		msg(d, true, "malformed CONNECT");
		w_hex(d, "data", body, len);
		return;
	}
	w_num(d, "protocol_level", c.level, 0, c.level == 4 ? "3.1.1" : NULL);
	w_bool(d, "clean_session", c.clean_session);
	w_num(d, "keep_alive_s", c.keepalive_s, 0, NULL);
	w_text(d, "client_id", c.client_id, c.client_id_len);
	if (c.has_will)
	{
		w_open(d, "will", false);
		w_text(d, "topic", c.will_topic, c.will_topic_len);
		w_num(d, "qos", c.will_qos, 0, NULL);
		w_bool(d, "retain", c.will_retain);
		w_hex(d, "message", c.will_message, c.will_message_len);
		w_close(d);
	}
	if (c.has_username)
		w_text(d, "username", c.username, c.username_len);
	/* The password is a secret: only its presence is shown. */
	w_bool(d, "password_present", c.has_password);
}

static void
mqtt_publish(dec_t* d, u8 first, const u8* body, u32 len)
{
	mqtt_publish_t	p;
	bool		printable = true;

	if (!mqtt_parse_publish(first, body, len, &p))
	{
		msg(d, true, "malformed PUBLISH");
		w_hex(d, "data", body, len);
		return;
	}
	w_num(d, "qos", p.qos, 0, NULL);
	w_bool(d, "dup", p.dup);
	w_bool(d, "retain", p.retain);
	w_text(d, "topic", p.topic, p.topic_len);
	if (p.qos > 0)
		w_num(d, "packet_id", p.packet_id, 4, NULL);
	w_num(d, "payload_length", p.payload_len, 0, NULL);
	for (u32 i = 0; i < p.payload_len; i++)
		printable = printable && p.payload[i] >= 0x20 && p.payload[i] <= 0x7E;
	if (printable)
		w_text(d, "payload_text", p.payload, p.payload_len);
	w_hex(d, "payload", p.payload, p.payload_len);
}

static void
mqtt_subscribe(dec_t* d, u8 first, const u8* body, u32 len)
{
	mqtt_subscribe_t	s;
	mqtt_filter_t		f;
	u32			offset = 0;
	u32			shown = 0;

	if (!mqtt_parse_subscribe(first, body, len, &s))
	{
		msg(d, true, "malformed %s", first == MQTT_UNSUBSCRIBE ? "UNSUBSCRIBE" : "SUBSCRIBE");
		w_hex(d, "data", body, len);
		return;
	}
	w_num(d, "packet_id", s.packet_id, 4, NULL);
	w_num(d, "filter_count", s.count, 0, NULL);
	w_open(d, "filters", true);
	while (shown < DEC_MAX_ITEMS &&
	       mqtt_filter_next(&s, &offset, &f))
	{
		w_open(d, NULL, false);
		w_text(d, "filter", f.filter, f.filter_len);
		if (!s.unsubscribe)
			w_num(d, "qos", f.qos, 0, NULL);
		w_close(d);
		shown++;
	}
	w_close(d);
}

/** @brief The fields after the fixed header of a packet of type `first >> 4`. */
static void
mqtt_fields(dec_t* d, u8 first, const u8* body, u32 len)
{
	u8	type = first >> 4;
	u8	flags = first & 0x0F;
	u16	id = 0;

	switch (first & 0xF0)
	{
	case MQTT_CONNECT:
	{
		if (flags != 0)
			msg(d, true, "CONNECT has no flags, this one has 0x%X", flags);
		else
			mqtt_connect(d, first, body, len);
	} break;
	case MQTT_PUBLISH: { mqtt_publish(d, first, body, len); } break;
	case MQTT_SUBSCRIBE & 0xF0:
	case MQTT_UNSUBSCRIBE & 0xF0: { mqtt_subscribe(d, first, body, len); } break;
	case MQTT_CONNACK:
	{
		if (flags != 0 ||
		    len != 2)
		{
			msg(d, true, "malformed CONNACK");
			w_hex(d, "data", body, len);
			break;
		}
		w_bool(d, "session_present", (body[0] & 1) != 0);
		w_num(d, "return_code", body[1], 0, body[1] ? mqtt_connack_text(body[1]) : "accepted");
	} break;
	case MQTT_SUBACK:
	{
		if (flags != 0 ||
		    len < 3)
		{
			msg(d, true, "malformed SUBACK");
			w_hex(d, "data", body, len);
			break;
		}
		w_num(d, "packet_id", (u32)body[0] << 8 | body[1], 4, NULL);
		w_open(d, "return_codes", true);
		for (u32 i = 2; i < len && i < 2 + DEC_MAX_ITEMS; i++)
		{
			if (body[i] > 2 &&
			    body[i] != 0x80)
				msg(d, false, "0x%02X is not a SUBACK return code", body[i]);
			w_listitem(d, body[i] == 0 ? "QoS 0" : body[i] == 1 ? "QoS 1" : body[i] == 2 ? "QoS 2" :
				   body[i] == 0x80 ? "failure" : "unknown");
		}
		w_close(d);
	} break;
	case MQTT_PUBACK:
	case MQTT_PUBREC:
	case MQTT_PUBREL & 0xF0:
	case MQTT_PUBCOMP:
	case MQTT_UNSUBACK:
	{
		u8 expected = type == (MQTT_PUBREL >> 4) ? MQTT_PUBREL : (u8)(first & 0xF0);

		if (!mqtt_parse_ack(first, expected, body, len, &id))
		{
			msg(d, true, "malformed %s", MQTT_TYPE_NAMES[type]);
			w_hex(d, "data", body, len);
			break;
		}
		w_num(d, "packet_id", id, 4, NULL);
	} break;
	default:
	{
		if (flags != 0 ||
		    len != 0)
		{
			msg(d, true, "%s has no flags and no body", MQTT_TYPE_NAMES[type]);
			w_hex(d, "data", body, len);
		}
	} break;
	}
}

elk_result_t
decode_mqtt_packet(const u8* data, u32 size, bool json, char* out, u32 cap, u32* len)
{
	dec_t		d = { .out = out, .cap = cap, .json = json };
	const u8*	body = NULL;
	u32		body_len = 0;
	u32		used = 0;
	u8		first = 0;
	int		split;

	if (!out ||
	    cap == 0 ||
	    !len ||
	    (!data && size > 0) ||
	    size > DECODE_MAX_FRAME)
		return ELK_ERR_INVALID;
	out[0] = '\0';
	*len   = 0;
	if (json)
		put(&d, "{");
	w_num(&d, "bytes", size, 0, NULL);
	w_str(&d, "framing", "mqtt");
	split = mqtt_packet_split(data, size, &first, &body, &body_len, &used);
	if (size > 0 &&
	    (data[0] >> 4) != 0 &&
	    MQTT_TYPE_NAMES[data[0] >> 4])
	{
		w_num(&d, "type", data[0] >> 4, 0, MQTT_TYPE_NAMES[data[0] >> 4]);
		w_num(&d, "flags", data[0] & 0x0F, 1, NULL);
	}
	if (size == 0 ||
	    (split == 0))
		msg(&d, true, "truncated: the packet is not whole");
	else if (split < 0)
		msg(&d, true, "the remaining length is malformed");
	else
	{
		w_num(&d, "remaining_length", body_len, 0, NULL);
		if (!MQTT_TYPE_NAMES[first >> 4])
			msg(&d, true, "0x%X is not an MQTT packet type", first >> 4);
		else
			mqtt_fields(&d, first, body, body_len);
		if (used < size)
		{
			msg(&d, true, "%u byte%s after the packet (decode one packet at a time)", size - used,
			    size - used == 1 ? "" : "s");
			w_hex(&d, "extra", data + used, size - used);
		}
	}
	flush_msgs(&d);
	if (json)
		put(&d, "}");
	if (!d.trunc)
		d.out[d.len] = '\0';
	*len = d.len;
	if (d.trunc)
		return ELK_ERR_NOMEM;
	return d.any_fatal ? ELK_ERR_FRAME : ELK_OK;
}

elk_result_t
decode_frame(const u8* data, u32 size, decode_framing_t framing, decode_direction_t direction,
	     bool json, char* out, u32 cap, u32* len)
{
	dec_t		d = { .out = out, .cap = cap, .json = json };
	decode_framing_t found[3];
	u32		count = 0;
	bool		all_fatal = true;
	const char*	reason = NULL;

	if (!out ||
	    cap == 0 ||
	    !len ||
	    (!data && size > 0) ||
	    size > DECODE_MAX_FRAME)
		return ELK_ERR_INVALID;
	out[0] = '\0';
	*len   = 0;
	if (json)
		put(&d, "{");

	if (framing == DECODE_FRAMING_AUTO)
	{
		if (fits_mbap(data, size))
			found[count++] = DECODE_FRAMING_MBAP;
		if (fits_rtu(data, size))
			found[count++] = DECODE_FRAMING_RTU;
		if (fits_ascii(data, size))
			found[count++] = DECODE_FRAMING_ASCII;
		if (count == 1)
		{
			framing = found[0];
			reason  = FRAMING_REASONS[framing];
		}
		else if (count == 0)
		{
			if (size > 0 &&
			    data[0] == ':')
				framing = DECODE_FRAMING_ASCII;
			else if (size >= 8 &&
				 get_be16(data + 2) == 0 &&
				 get_be16(data + 4) >= 2 &&
				 get_be16(data + 4) <= MODBUS_MAX_PDU + 1)
				framing = DECODE_FRAMING_MBAP;
			else
				framing = DECODE_FRAMING_RTU;
			reason  = "no framing validates; assumed the closest one";
		}
	}
	if (count > 1)
	{
		w_num(&d, "bytes", size, 0, NULL);
		w_bool(&d, "ambiguous", true);
		w_open(&d, "candidates", true);
		for (u32 i = 0; i < count; i++)
		{
			d.any_fatal = false;
			w_open(&d, NULL, false);
			emit_frame(&d, data, size, found[i], "valid in this framing too", direction);
			w_close(&d);
			all_fatal = all_fatal && d.any_fatal;
		}
		w_close(&d);
		d.any_fatal = all_fatal;	/* one candidate that decodes cleanly is enough */
	}
	else
		emit_frame(&d, data, size, framing, reason, direction);

	if (json)
		put(&d, "}");
	if (!d.trunc)
		d.out[d.len] = '\0';
	*len = d.len;
	if (d.trunc)
		return ELK_ERR_NOMEM;
	return d.any_fatal ? ELK_ERR_FRAME : ELK_OK;
}
