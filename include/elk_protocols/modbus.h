/**
 * @file
 * @brief Public C API of elk for Modbus: the types and calls that only make sense for Modbus (the tables, function-code requests,
 *        the frame decoder, register encodings, RTU timing, the Modbus parts of a device).
 *
 * Every name starts with elk_modbus_. It is included by elk.h, so a program includes elk.h only. The
 * protocol-agnostic calls (elk_client_read(), elk_client_write(), elk_device_read() and so on) stay in elk.h.
 */
#ifndef ELK_PROTOCOLS_MODBUS_TYPES_H
#define ELK_PROTOCOLS_MODBUS_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum elk_modbus_space_t elk_modbus_space_t;
typedef enum elk_modbus_id_object_kind_t elk_modbus_id_object_kind_t;
typedef struct elk_modbus_id_object_t elk_modbus_id_object_t;
typedef struct elk_modbus_file_record_t elk_modbus_file_record_t;
typedef struct elk_modbus_fifo_t elk_modbus_fifo_t;
typedef struct elk_modbus_canopen_object_t elk_modbus_canopen_object_t;
typedef struct elk_modbus_client_file_record_t elk_modbus_client_file_record_t;
typedef struct elk_modbus_request_t elk_modbus_request_t;
typedef enum elk_modbus_framing_t elk_modbus_framing_t;
typedef enum elk_modbus_direction_t elk_modbus_direction_t;
typedef struct elk_modbus_device_options_t elk_modbus_device_options_t;
typedef struct elk_modbus_endpoint_options_t elk_modbus_endpoint_options_t;

/** @brief The four Modbus data tables. */
enum elk_modbus_space_t
{
	ELK_MODBUS_COIL,		/**< read/write bit     (FC 01, 05, 15) */
	ELK_MODBUS_DISCRETE,	/**< read-only bit      (FC 02)         */
	ELK_MODBUS_INPUT,		/**< read-only 16 bits  (FC 04)         */
	ELK_MODBUS_HOLDING,		/**< read/write 16 bits (FC 03, 06, 16) */
	ELK_MODBUS_SPACE_COUNT,	/**< number of tables */
};

/** @brief A CANopen object of an elk_device_options_t, as elk_modbus_device_add_canopen_object(). */
struct elk_modbus_canopen_object_t
{
	uint8_t		node;		/**< node id, 1-127 */
	uint8_t		subindex;	/**< object subindex */
	uint16_t	index;		/**< object index */
	uint16_t	length;		/**< object size in bytes, 1-238 */
	const uint8_t*	data;		/**< `length` initial bytes, copied */
};

/** @brief A FIFO queue of an elk_device_options_t, as elk_modbus_device_add_fifo(). */
struct elk_modbus_fifo_t
{
	uint16_t	address;	/**< FIFO pointer address */
	uint16_t	count;		/**< initial number of values, 0-31 */
	const uint16_t*	values;		/**< `count` values, copied; may be NULL when `count` is 0 */
};

/** @brief Consecutive file records of an elk_device_options_t, as elk_modbus_device_add_file_record(). */
struct elk_modbus_file_record_t
{
	uint16_t	file;		/**< file number, 1-65535 */
	uint16_t	record;		/**< first record number */
	uint16_t	count;		/**< number of records, 1-126 */
	const uint16_t*	values;		/**< `count` initial values, copied */
};

/** @brief One identification object of an elk_device_options_t. */
struct elk_modbus_id_object_t
{
	uint8_t		id;	/**< an elk_modbus_id_object_kind_t, or 128-255 for an extended object */
	const char*	value;	/**< text, at most 244 bytes, copied; not empty for an extended object */
};

/** @brief The standard objects of Read Device Identification (FC 43 / 14). */
enum elk_modbus_id_object_kind_t
{
	ELK_MODBUS_ID_VENDOR_NAME,		/**< default "elk" */
	ELK_MODBUS_ID_PRODUCT_CODE,		/**< default "elk" */
	ELK_MODBUS_ID_MAJOR_MINOR_REVISION,	/**< default "1.0" */
	ELK_MODBUS_ID_VENDOR_URL,		/**< default "" */
	ELK_MODBUS_ID_PRODUCT_NAME,		/**< default "" */
	ELK_MODBUS_ID_MODEL_NAME,		/**< default "" */
	ELK_MODBUS_ID_USER_APPLICATION_NAME,	/**< default "" */
};

/** @brief Whether a captured PDU is a request or a response, for elk_modbus_decode_frame(). */
enum elk_modbus_direction_t
{
	ELK_MODBUS_DIRECTION_AUTO,		/**< infer it from the length and the byte count */
	ELK_MODBUS_DIRECTION_REQUEST,
	ELK_MODBUS_DIRECTION_RESPONSE,
};

/** @brief The ADU format of a captured frame, for elk_modbus_decode_frame(). */
enum elk_modbus_framing_t
{
	ELK_MODBUS_FRAMING_AUTO,	/**< detect it: ':' and a valid LRC is ASCII, protocol id 0 and a matching length is MBAP, a valid CRC is RTU */
	ELK_MODBUS_FRAMING_MBAP,	/**< Modbus TCP/UDP: 7-byte MBAP header and PDU */
	ELK_MODBUS_FRAMING_RTU,	/**< address, PDU, CRC (low byte first) */
	ELK_MODBUS_FRAMING_ASCII,	/**< ':', hex of address, PDU and LRC, CR LF */
};

/**
 * @brief A request for elk_modbus_request(): what to ask and where the reply goes.
 *
 * Zero the struct, then set the inputs; the exception code of an exception reply is read with
 * elk_modbus_last_exception().
 */
struct elk_modbus_request_t
{
	uint8_t		unit;		/**< in: unit id to ask; 1-255 in the MBAP modes, 1-247 in the RTU and ASCII modes (0 broadcasts there, and only writes make sense) */
	uint8_t		function_code;	/**< in: function code of the request, 1-127 */
	const uint8_t*	data;		/**< in: request data after the function code, may be NULL when data_len is 0 */
	size_t		data_len;	/**< in: bytes of data, at most 252 */
	uint8_t*	reply;		/**< in: receives the reply data after the function code; may be NULL when reply_cap is 0 */
	size_t		reply_cap;	/**< in: size of reply */
	size_t		reply_len;	/**< out: reply data length; set to 0 on failure and for a broadcast */
};

/** @brief One sub-request of elk_modbus_read_file_records() or elk_modbus_write_file_records(). */
struct elk_modbus_client_file_record_t
{
	uint16_t	file;		/**< file number, 1-65535 */
	uint16_t	record;		/**< first record, 0-9999 */
	uint16_t	length;		/**< number of 16-bit records, at least 1 (record + length - 1 at most 9999) */
	uint16_t*	values;		/**< length values: filled by a read, written by a write */
};

/**
 * @brief The Modbus-only parts of an elk_device_options_t (`modbus`).
 *
 * Zero is the default for every field. The arrays are copied.
 */
struct elk_modbus_device_options_t
{
	bool			any_unit;	/**< also answer every unit id no other device has */
	uint8_t			gateway_unit;	/**< unit id sent to that remote; 0 = the unit of each
						     request */
	const elk_modbus_file_record_t*	file_records;	/**< file records (FC 20 and 21), copied */
	uint32_t			file_record_count;	/**< number of entries in `file_records` */
	const elk_modbus_fifo_t*		fifos;		/**< FIFO queues (FC 24), copied */
	uint32_t			fifo_count;	/**< number of entries in `fifos` */
	const elk_modbus_canopen_object_t*	canopen_objects;	/**< CANopen objects (FC 43 / 13), copied */
	uint32_t			canopen_object_count;	/**< number of entries in `canopen_objects` */
	const elk_modbus_id_object_t*		device_id_objects;	/**< identification objects (FC 43 / 14), each id
							     once, at most 32 from 128 up, copied */
	uint32_t			device_id_object_count;	/**< number of entries in `device_id_objects` */
	const uint8_t*			server_id_additional_data;	/**< additional data of Report Server ID
							     (FC 17), copied */
	uint32_t			server_id_additional_data_len;	/**< bytes of `server_id_additional_data`, at most 249 */
	const uint8_t*			com_event_log;	/**< event bytes of Get Comm Event Log (FC 12),
							     copied */
	uint32_t			com_event_log_count;	/**< number of entries in `com_event_log`, at most 64 */
	uint8_t				server_id;	/**< server id byte of Report Server ID (FC 17) */
	bool				has_run_indicator;	/**< use `run_indicator` instead of 255 */
	uint8_t				run_indicator;	/**< run indicator byte of FC 17 (255 run, 0 off) */
	uint8_t				exception_status;	/**< byte of Read Exception Status (FC 07) */
	uint16_t			com_status;	/**< status word of FC 11 and 12: 0 ready, 65535 busy */
};

/**
 * @brief The Modbus-only parts of an elk_endpoint_options_t (`modbus`): RTU timing and broadcast.
 *
 * Zero is the default for every field.
 */
struct elk_modbus_endpoint_options_t
{
	uint32_t	frame_gap_ms;		/**< RTU transports: inter-frame gap override; 0 = auto */
	bool		strict_t15;		/**< RTU byte streams: discard frames with a t1.5 gap */
	bool		broadcast_execute;	/**< RTU modes: run unit-0 requests (still no reply) */
	bool		char_timing;		/**< RTU byte streams: date every character (t1.5 and t3.5 between them) and, off a real serial port, send replies at the line rate; needs `baud` (a device may take it from the tty); supersedes `strict_t15` */
};

#endif

/* The calls need the types of elk.h, which includes this file twice: once for the types above and, when it is
 * done, once for the calls below. Included first, this file pulls elk.h in at the end of the types. */
#ifndef ELK_CALLS_DECLARED
#include "../elk.h"
#endif

#if defined(ELK_CALLS_DECLARED) && !defined(ELK_PROTOCOLS_MODBUS_H)
#define ELK_PROTOCOLS_MODBUS_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Makes a device also answer every unit id that no device of the context has.
 *
 * Exact unit ids still win. RTU and ASCII never answer the broadcast address 0 or the reserved
 * addresses 248-255 this way; on Modbus TCP/UDP unit 0 and 255 are ordinary addresses. Only one
 * device of an endpoint can have it (the `(any-unit on)` config key does the same); devices of
 * separate endpoints may each have it. elk_device_add_endpoint() and elk_endpoint_create() also
 * reject a second such device on one endpoint.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param on true to enable, false to disable.
 * @return ELK_OK, or ELK_ERR_INVALID if @p dev is NULL or another device that shares an
 *         endpoint with it already has it. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_modbus_device_set_any_unit(elk_t* ctx, const char* device, bool on);

/**
 * @brief Adds file records to a device, as `(file N (record R (values ...)))` does in a config.
 *
 * Clients read them with FC 14 and write them with FC 15. Records of one file must not overlap.
 * The host reads and changes them with elk_device_read_file_records() and
 * elk_device_write_file_records(); those never call the access hook and never run point
 * callbacks or actions. Values are 16-bit registers.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param file File number, 1-65535.
 * @param record First record number; @p record + @p count - 1 must be at most 9999.
 * @param count Number of records, 1-126.
 * @param values @p count initial register values; copied.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument or an invalid range, an overlap,
 *         too many files (16) or records per file (64), or out of memory. The message is in
 *         elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_modbus_device_add_file_record(elk_t* ctx, const char* device, uint16_t file, uint16_t record,
							      uint16_t count, const uint16_t* values);

/**
 * @brief Adds a FIFO queue that clients read with FC 18 at @p address.
 *
 * Storage always has capacity for 31 values (the Modbus maximum), so elk_device_set_fifo() can
 * grow the queue later.
 * @param ctx Context.
 * @param device Name of the device.
 * @param address FIFO pointer address.
 * @param count Initial number of values, 0-31.
 * @param values @p count values; copied; may be NULL when @p count is 0.
 * @return ELK_OK, or ELK_ERR_INVALID for a duplicate address, too many values or queues
 *         (16), or out of memory. The message is in elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_modbus_device_add_fifo(elk_t* ctx, const char* device, uint16_t address, uint16_t count,
						       const uint16_t* values);

/**
 * @brief Adds a CANopen object served by FC 2B/0D, as `(canopen-object ...)` does in a config.
 * @param ctx Context.
 * @param device Name of the device.
 * @param node Node id, 1-127.
 * @param index Object index.
 * @param subindex Object subindex.
 * @param length Object size in bytes, 1-238; fixed for the object's lifetime.
 * @param data @p length initial bytes; copied.
 * @return ELK_OK, or ELK_ERR_INVALID for an invalid node or length, a duplicate (node,
 *         index, subindex), too many objects (64) or a NULL argument. The message is in
 *         elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_modbus_device_add_canopen_object(elk_t* ctx, const char* device, uint8_t node, uint16_t index,
								 uint8_t subindex, uint16_t length, const uint8_t* data);

/**
 * @brief Checks that a server answers: one FC 08 Return Query Data round trip.
 *
 * Frames the request like the mode does and works for the TCP, UDP, RTU-over-TCP/UDP and
 * ASCII-over-TCP/UDP modes. A bind of 0.0.0.0 or :: is reached through loopback. A TLS endpoint
 * is only connected to, since the probe has no client certificate. A fault that drops or delays
 * replies on @p unit_id makes the probe fail. It blocks the calling thread, so it cannot probe a
 * endpoint stepped by the same thread: call it from another thread or process. It needs no context
 * or config, uses blocking sockets with a deadline and does not allocate. It is the client side of
 * `elk --health`.
 *
 * @param options Settings of the endpoint to probe, e.g. from elk_config_endpoint_options().
 * @param unit_id Unit to ask; not 0 (broadcast is never answered).
 * @param timeout_ms Time to wait for the reply.
 * @return ELK_OK for the echo or a Modbus exception reply; ELK_ERR_INVALID for a serial or
 *         fd mode, unit 0, an address that is neither an IP address nor a resolvable host name or NULL options;
 *         ELK_ERR_IO when the connection, send or receive fails, ELK_ERR_TIMEOUT when no
 *         reply comes in time, ELK_ERR_FRAME for a malformed or unexpected reply. With no
 *         context the message is kept per thread: elk_last_error(NULL).
 */
ELK_API elk_result_t	elk_modbus_probe(const elk_endpoint_options_t* options, uint8_t unit_id,
					     uint32_t timeout_ms);

/**
 * @brief Computes the RTU timing an endpoint would use.
 * @param baud Baud rate; 0 = unknown.
 * @param frame_gap_ms Explicit inter-frame gap; 0 = derive it.
 * @param t35_us Receives the Modbus t3.5 in microseconds (0 when @p baud is 0); may be NULL.
 * @param gap_ms Receives the inter-frame gap in milliseconds: @p frame_gap_ms if nonzero, else
 *        derived from @p baud, else 20; may be NULL.
 */
ELK_API void		elk_modbus_rtu_timing(uint32_t baud, uint32_t frame_gap_ms,
					  uint32_t* t35_us, uint32_t* gap_ms);

/**
 * @brief Decodes one captured Modbus frame into readable text or one JSON object.
 *
 * The output lists the ADU fields (MBAP transaction/protocol/length/unit, RTU or ASCII address and
 * CRC or LRC with whether it matches), the function code and its name, the direction, and every
 * field of the PDU of each function code elk supports (sub-function names, file records,
 * device identification objects, CANopen, exception names); other function codes print their data
 * raw. With ELK_MODBUS_FRAMING_AUTO or ELK_MODBUS_DIRECTION_AUTO the output says why it chose; a frame
 * valid in several framings prints each candidate. A damaged frame (bad checksum, wrong length,
 * truncated fields) still prints every field that could be read, then lists the problems in
 * `errors` (and `ok` is false). Values an endpoint would refuse are listed in `warnings`. The offsets
 * in messages count bytes of the frame (of the decoded bytes for ASCII). The text is JSON when
 * @p json is true: compact, one object, no trailing newline; the text format ends each line with a
 * newline. It needs no context, does not allocate and may be called from any thread.
 *
 * @param data The frame bytes (for ASCII the characters, `:` first).
 * @param size Bytes in @p data, at most 4096.
 * @param framing The ADU format, or ELK_MODBUS_FRAMING_AUTO.
 * @param direction Request or response, or ELK_MODBUS_DIRECTION_AUTO.
 * @param json true for a JSON object, false for text.
 * @param out Receives the NUL-terminated output.
 * @param cap Size of @p out; ELK_MAX_DECODE_BUFFER always suffices.
 * @param len Receives the output length without the NUL.
 * @return ELK_OK; ELK_ERR_FRAME if the frame is malformed (the output is complete);
 *         ELK_ERR_NOMEM if @p out was too small (the output is cut); ELK_ERR_INVALID for
 *         NULL arguments, @p cap 0 or @p size above 4096.
 */
ELK_API elk_result_t	elk_modbus_decode_frame(const uint8_t* data, size_t size, elk_modbus_framing_t framing,
						    elk_modbus_direction_t direction, bool json, char* out,
						    size_t cap, size_t* len);

/**
 * @brief Exception code of the most recent ELK_ERR_EXCEPTION on a client.
 *
 * 1 illegal function, 2 illegal data address, 3 illegal data value, 4 endpoint failure, 11 gateway
 * target failed to respond; the endpoint may use others.
 *
 * @param client Client.
 * @return The code, 0 if no call was answered with an exception yet.
 */
ELK_API uint8_t	elk_modbus_last_exception(const elk_client_t* client);

/**
 * @brief Sends any request and returns the reply, for function codes the typed calls do not cover
 *        (including user-defined ones).
 *
 * The request data follows the function code on the wire; the reply data (without the function
 * code) is copied to the request's reply buffer. A reply with the exception bit set is
 * ELK_ERR_EXCEPTION, with elk_modbus_last_exception() holding the code. In the RTU and ASCII
 * modes unit 0 is the broadcast address: the request is sent, nothing is awaited and reply_len is 0.
 *
 * Every call that takes a @p unit uses it as the endpoint's unit id: 1-255 in the MBAP modes and
 * 1-247 in the RTU and ASCII modes (0 broadcasts there, and only writes make sense).
 *
 * @param client Client.
 * @param request Inputs and reply buffer, see elk_modbus_request_t; reply_len is written.
 * @return ELK_OK; ELK_ERR_INVALID for a NULL client or request or an out-of-range value;
 *         ELK_ERR_IO (connect, send or receive failed, or the endpoint closed the connection:
 *         the next call reconnects); ELK_ERR_TIMEOUT; ELK_ERR_EXCEPTION; ELK_ERR_FRAME
 *         (malformed reply, wrong function code, or a reply longer than reply_cap). The
 *         message is in elk_client_last_error().
 */
ELK_API elk_result_t	elk_modbus_request(elk_client_t* client, elk_modbus_request_t* request);

/**
 * @brief Changes bits of a holding register (function code 22): new = (old AND and_mask) OR
 *        (or_mask AND NOT and_mask).
 * @param client Client.
 * @param unit Unit id; 0 broadcasts in the RTU and ASCII modes.
 * @param address Register.
 * @param and_mask Bits to keep.
 * @param or_mask Bits to set where @p and_mask is 0.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_mask_write_register(elk_client_t* client, uint8_t unit,
								  uint16_t address, uint16_t and_mask, uint16_t or_mask);

/**
 * @brief Writes holding registers, then reads holding registers, in one request (function code 23).
 * @param client Client.
 * @param unit Unit id.
 * @param read_address First register to read.
 * @param read_count Registers to read, 1-125.
 * @param read_values Receives @p read_count raw values.
 * @param write_address First register to write.
 * @param write_count Registers to write, 1-121.
 * @param write_values @p write_count raw values.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_read_write_registers(elk_client_t* client, uint8_t unit,
								   uint16_t read_address, uint16_t read_count,
								   uint16_t* read_values, uint16_t write_address,
								   uint16_t write_count, const uint16_t* write_values);

/**
 * @brief Reads device identification objects (function code 43, MEI type 14), following up a
 *        reply that says more objects follow until the endpoint has sent them all.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param read_code 1 basic (objects 0-2), 2 regular (0-6), 3 extended (0-6, then 0x80-0xFF) or
 *        4 the one object @p object_id.
 * @param object_id First object to read (0 from the start; the object itself with code 4).
 * @param out Receives the objects as [id][length][value bytes] triples, all replies joined.
 * @param cap Size of @p out.
 * @param out_len Receives the bytes written to @p out.
 * @param conformity Receives the conformity level of the endpoint (0x81-0x83, 0x01-0x03 for
 *        individual access); NULL to ignore.
 * @return ELK_OK or an error as for elk_modbus_request(); ELK_ERR_FRAME for a reply that
 *         does not match the request or the objects that do not fit @p cap.
 */
ELK_API elk_result_t	elk_modbus_read_device_identification(elk_client_t* client, uint8_t unit,
									 uint8_t read_code, uint8_t object_id,
									 uint8_t* out, size_t cap, size_t* out_len,
									 uint8_t* conformity);

/**
 * @brief Reads the exception status byte (function code 07).
 *
 * @param client Client.
 * @param unit Unit id.
 * @param status Receives the status byte.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_read_exception_status(elk_client_t* client, uint8_t unit,
								    uint8_t* status);

/**
 * @brief Sends a diagnostics request (function code 08) and returns the reply data.
 *
 * The endpoint must echo the sub-function. Sub-function 0x0000 (Return Query Data) echoes @p data
 * (a multiple of 2 bytes for a elk endpoint); the others take and return 2 bytes.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param sub_function Sub-function code.
 * @param data Request data after the sub-function; may be NULL when @p data_len is 0.
 * @param data_len Bytes in @p data, at most 250.
 * @param out Receives the reply data after the sub-function.
 * @param cap Size of @p out.
 * @param out_len Receives the bytes written to @p out.
 * @return ELK_OK or an error as for elk_modbus_request(); ELK_ERR_FRAME when the
 *         sub-function is not echoed.
 */
ELK_API elk_result_t	elk_modbus_diagnostics(elk_client_t* client, uint8_t unit,
							  uint16_t sub_function, const uint8_t* data,
							  size_t data_len, uint8_t* out, size_t cap,
							  size_t* out_len);

/**
 * @brief Reads the communication event counter (function code 0B).
 *
 * @param client Client.
 * @param unit Unit id.
 * @param status Receives the status word (0 ready, 0xFFFF busy).
 * @param event_count Receives the event counter.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_get_comm_event_counter(elk_client_t* client, uint8_t unit,
								     uint16_t* status, uint16_t* event_count);

/**
 * @brief Reads the communication event log (function code 0C).
 *
 * @param client Client.
 * @param unit Unit id.
 * @param status Receives the status word.
 * @param event_count Receives the event counter.
 * @param message_count Receives the message counter.
 * @param events Receives the event bytes (at most 64).
 * @param cap Size of @p events; 64 is always enough.
 * @param events_len Receives the number of event bytes.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_get_comm_event_log(elk_client_t* client, uint8_t unit,
								 uint16_t* status, uint16_t* event_count,
								 uint16_t* message_count, uint8_t* events,
								 size_t cap, size_t* events_len);

/**
 * @brief Reads the server id report (function code 11).
 *
 * The data is device specific; elk devices send the server id, the run indicator (0xFF on) and
 * their additional data, in that order.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param out Receives the report data.
 * @param cap Size of @p out; 249 is always enough.
 * @param out_len Receives the bytes written to @p out.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_report_server_id(elk_client_t* client, uint8_t unit,
							       uint8_t* out, size_t cap, size_t* out_len);

/**
 * @brief Reads file records (function code 14); one reply answers every sub-request.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param records 1-35 sub-requests; each `values` must have room for `length` values and is filled
 *        from the reply.
 * @param count Number of sub-requests.
 * @return ELK_OK or an error as for elk_modbus_request(); ELK_ERR_FRAME when the reply
 *         does not have the shape of the request.
 */
ELK_API elk_result_t	elk_modbus_read_file_records(elk_client_t* client, uint8_t unit,
								const elk_modbus_client_file_record_t* records,
								size_t count);

/**
 * @brief Writes file records (function code 15); all or nothing.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param records Sub-requests; the byte total of the request (7 + 2 x length each) is at most 251.
 * @param count Number of sub-requests, at least 1.
 * @return ELK_OK or an error as for elk_modbus_request(); ELK_ERR_FRAME when the reply is
 *         not an echo of the request.
 */
ELK_API elk_result_t	elk_modbus_write_file_records(elk_client_t* client, uint8_t unit,
								 const elk_modbus_client_file_record_t* records,
								 size_t count);

/**
 * @brief Reads a FIFO queue (function code 18).
 *
 * @param client Client.
 * @param unit Unit id.
 * @param address FIFO pointer address.
 * @param values Receives the queued values.
 * @param cap Size of @p values; 31 is always enough.
 * @param count Receives the number of values (0-31).
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_read_fifo(elk_client_t* client, uint8_t unit, uint16_t address,
							uint16_t* values, size_t cap, size_t* count);

/**
 * @brief Sends a CANopen general reference request (function code 2B, MEI type 0D).
 *
 * The request is the bytes after the MEI type: control byte, reserved byte 0, optional network id
 * and data type, node, index, subindex, start, count and the data of a write. On success the
 * reply is the bytes after the MEI type (control byte onward, echoing the request).
 *
 * A failure of the CANopen service (`AB FF len 0D AE|CE ...`) is a ELK_ERR_EXCEPTION with
 * elk_modbus_last_exception() 0xFF; @p reply then holds the bytes after the function code
 * (`FF len 0D AE|CE payload`) so the caller can decode it. A plain Modbus exception leaves its one
 * code byte in @p reply.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param request Request bytes after `2B 0D`.
 * @param request_len Bytes in @p request, 1-250.
 * @param reply Receives the reply bytes described above.
 * @param cap Size of @p reply.
 * @param reply_len Receives the bytes written to @p reply.
 * @return ELK_OK or an error as for elk_modbus_request().
 */
ELK_API elk_result_t	elk_modbus_canopen_request(elk_client_t* client, uint8_t unit,
							      const uint8_t* request, size_t request_len,
							      uint8_t* reply, size_t cap, size_t* reply_len);

/**
 * @brief Decodes one value from registers, the way a point of that type, word order and byte order is read.
 *
 * A number takes 1 register for U16/S16, 2 for U32/S32/F32 and 4 for U64/S64/F64 (the register layouts
 * are in the table at elk_point_t, for example ABCD is ELK_WORDS_HIGH_FIRST with ELK_BYTES_BIG). The
 * result is exact in the type: a 64-bit integer keeps its 64 bits and a float its bit pattern. A text
 * (ELK_TYPE_STRING) is two ASCII bytes per register, the first byte in the high byte unless the byte
 * order is little, and ends at the first zero byte or after 2 * @p count bytes.
 * It is the code that serves the points, so what a client reads back with the same type and orders
 * is what elk_modbus_value_to_registers() wrote. It needs no context and no lock, and keeps no error message.
 *
 * @param regs The registers, in the order they came off the wire (low address first).
 * @param count How many registers @p regs holds: at least the width of the type; for a text, how many hold it (at most 123).
 * @param type The register encoding; not ELK_TYPE_BOOL (a bit, not a register) and without ELK_RANGED.
 * @param word_order Which register of a 32- or 64-bit value comes first; ignored for the other types.
 * @param byte_order ELK_BYTES_LITTLE swaps the two bytes of every register.
 * @param out Receives the type and the value. For a text, @c out->text and @c out->text_size are the buffer to fill (2 * @p count + 1 holds any text) and are left in place.
 * @return ELK_OK, ELK_ERR_INVALID for a NULL argument, a type that has no register encoding, an unknown order or too few registers, or ELK_ERR_NOMEM when a text was cut to fit (what fits is written, terminated).
 */
ELK_API elk_result_t	elk_modbus_registers_to_value(const uint16_t* regs, size_t count,
							  elk_value_type_t type, elk_word_order_t word_order,
							  elk_byte_order_t byte_order, elk_value_t* out);

/**
 * @brief Encodes one value into registers, the inverse of elk_modbus_registers_to_value().
 *
 * The type is the one of the value: nothing is converted, clamped or rounded, so a 64-bit integer
 * and the bit pattern of a float (NaN and infinity included) come out as they are. A text
 * (ELK_TYPE_STRING) is padded with zero bytes.
 *
 * @param value The value; its @c type is not ELK_TYPE_BOOL and has no ELK_RANGED flag.
 * @param word_order Which register of a 32- or 64-bit value comes first; ignored for the other types.
 * @param byte_order ELK_BYTES_LITTLE swaps the two bytes of every register.
 * @param regs Receives the registers.
 * @param count In: how many registers @p regs has room for (4 hold any number); for a text, how many registers to fill, 1 to 123. Out: how many were written.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument, a type that has no register encoding, an unknown order, too little room or a text that does not fit.
 */
ELK_API elk_result_t	elk_modbus_value_to_registers(const elk_value_t* value, elk_word_order_t word_order,
							  elk_byte_order_t byte_order, uint16_t* regs,
							  size_t* count);

#ifdef __cplusplus
}
#endif

#endif
