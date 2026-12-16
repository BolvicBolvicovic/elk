/**
 * @file
 * @brief Public C API of the elk library: an industrial device simulator and test toolkit to embed in a program.
 *
 * This is the only header a library user needs. It uses only <stdint.h>,
 * <stdbool.h> and <stddef.h> types and every symbol starts with elk_ or
 * ELK_. Link with libelk.so or libelk.a (see docs/user/library/library-start.md).
 *
 * Model: a elk_t context owns the devices and endpoints you create. Devices
 * come from a config file (elk_load_config) or are built in code
 * (elk_add_device + elk_device_add_point). An endpoint exposes the devices assigned to it (by
 * default all devices of the context) over one transport (TCP, RTU, ASCII, ...), and the host drives
 * it with elk_endpoint_step() from its own loop, or hands the thread over with
 * elk_endpoint_run().
 *
 * Rules:
 *  - Thread-safe per context. Every call that takes a context, one of its devices or one of
 *    its endpoints holds one recursive lock of that context for the call, so any thread may
 *    call them at any time, including while another thread runs elk_endpoint_run() or
 *    steps the endpoint. The step releases the lock while it waits for I/O and holds it while
 *    it answers requests. Hooks and callbacks run with the lock held on the stepping thread
 *    and may call back into the context. The exceptions: elk_endpoint_stop(),
 *    elk_stop() and the signal helpers take no lock (async-signal-safe, any thread; a
 *    running step notices within one second); a client (elk_client_t) is used by one thread
 *    at a time; elk_destroy() and elk_remove_endpoint() must not race with any other call
 *    on the same context or endpoint; logging settings are process-wide and belong to
 *    start-up; the message of elk_last_error() is shared by the threads of a context.
 *  - Nothing is allocated with malloc; memory comes from an mmap-backed arena
 *    owned by the context and is released by elk_destroy(). A device is
 *    addressed by its name, valid until elk_remove_device(); a pointer to a context is valid
 *    until elk_destroy().
 *  - An endpoint is addressed by its id, valid until elk_remove_endpoint() (or
 *    elk_destroy(), which closes every endpoint of the context).
 *  - Strings you pass in (paths, address, TLS files, names) are copied
 *    during the call; you may free them afterwards. Strings the library returns
 *    (elk_version, elk_endpoint_pty_name) are borrowed from the library or
 *    the endpoint and must not be freed or modified.
 *  - The library never installs signal handlers. Its sockets, TLS ones included, are written
 *    without raising SIGPIPE when the peer vanishes.
 *  - A fallible call reports failure one way only: it returns a elk_result_t, ELK_OK on
 *    success. A constructor hands the object back through its last parameter, which is set to NULL
 *    on failure (`elk_create(&ctx)`). The text of the failure is kept by the context:
 *    elk_last_error(). Only elk_create(), elk_probe() and elk_client_open(), which have
 *    no owner yet, keep their text per thread (elk_last_error(NULL)); a client keeps the text
 *    of its own calls (elk_client_last_error()). Successful calls leave the last error alone.
 *    Accessors that cannot fail with valid handles (counts, `*_at` lookups, defaults) return
 *    their value directly.
 */
#ifndef ELK_H
#define ELK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum elk_space_t elk_space_t;
typedef enum elk_protocol_t elk_protocol_t;
typedef enum elk_value_type_t elk_value_type_t;
typedef enum elk_word_order_t elk_word_order_t;
typedef enum elk_byte_order_t elk_byte_order_t;
typedef union elk_scalar_t elk_scalar_t;
typedef union elk_range_t elk_range_t;
typedef struct elk_value_t elk_value_t;
typedef enum elk_point_kind_t elk_point_kind_t;
typedef enum elk_corrupt_mode_t elk_corrupt_mode_t;
typedef struct elk_fault_t elk_fault_t;
typedef enum elk_ramp_mode_t elk_ramp_mode_t;
typedef enum elk_clock_field_t elk_clock_field_t;
typedef struct elk_id_t elk_id_t;
typedef enum elk_ids_merge_t elk_ids_merge_t;
typedef enum elk_config_source_t elk_config_source_t;
typedef struct elk_list_t elk_list_t;
typedef struct elk_point_t elk_point_t;
typedef struct elk_target_t elk_target_t;
typedef struct elk_mailbox_t elk_mailbox_t;
typedef struct elk_message_t elk_message_t;
typedef enum elk_id_object_kind_t elk_id_object_kind_t;
typedef struct elk_id_object_t elk_id_object_t;
typedef struct elk_file_record_t elk_file_record_t;
typedef struct elk_fifo_t elk_fifo_t;
typedef struct elk_canopen_object_t elk_canopen_object_t;
typedef struct elk_device_options_t elk_device_options_t;
typedef struct elk_remote_options_t elk_remote_options_t;
typedef enum elk_call_kind_t elk_call_kind_t;
typedef enum elk_reply_kind_t elk_reply_kind_t;
typedef struct elk_function_ids_t elk_function_ids_t;
typedef struct elk_call_t elk_call_t;
typedef struct elk_reply_t elk_reply_t;
typedef struct elk_function_t elk_function_t;
typedef struct elk_options_t elk_options_t;
typedef enum elk_fault_kind_t elk_fault_kind_t;
typedef struct elk_device_info_t elk_device_info_t;
typedef struct elk_action_t elk_action_t;
typedef enum elk_access_kind_t elk_access_kind_t;
typedef enum elk_access_target_t elk_access_target_t;
typedef struct elk_access_t elk_access_t;
typedef enum elk_fault_target_kind_t elk_fault_target_kind_t;
typedef struct elk_fault_target_t elk_fault_target_t;
typedef struct elk_custom_fault_t elk_custom_fault_t;
typedef enum elk_transport_t elk_transport_t;
typedef enum elk_parity_t elk_parity_t;
typedef enum elk_rs485_t elk_rs485_t;
typedef struct elk_rs485_options_t elk_rs485_options_t;
typedef enum elk_tls_version_t elk_tls_version_t;
typedef struct elk_endpoint_options_t elk_endpoint_options_t;
typedef struct elk_client_options_t elk_client_options_t;
typedef struct elk_remote_info_t elk_remote_info_t;
typedef struct elk_health_t elk_health_t;
typedef struct elk_state_change_t elk_state_change_t;
typedef struct elk_restart_options_t elk_restart_options_t;
typedef enum elk_state_t elk_state_t;
typedef enum elk_object_kind_t elk_object_kind_t;
typedef struct elk_client_file_record_t elk_client_file_record_t;
typedef struct elk_request_t elk_request_t;
typedef enum elk_frame_direction_t elk_frame_direction_t;
typedef struct elk_frame_t elk_frame_t;
typedef struct elk_poll_fd_t elk_poll_fd_t;
typedef enum elk_close_reason_t elk_close_reason_t;
typedef struct elk_connection_t elk_connection_t;
typedef enum elk_result_t elk_result_t;
typedef enum elk_log_level_t elk_log_level_t;
typedef enum elk_log_format_t elk_log_format_t;
typedef enum elk_framing_t elk_framing_t;
typedef enum elk_direction_t elk_direction_t;
/** @brief A context: owns devices, endpoints and their memory. */
typedef struct elk_t		elk_t;
/**
 * @brief Per-point on-read/on-write callback: runs when a Modbus client reads or writes the
 *        point it is attached to.
 *
 * It runs on the thread that steps the endpoint, with the context lock held, and may call the
 * other `elk_device_*` functions on the same device (for example elk_device_set_value() to
 * refresh a value before it is served). The pointers in the access (`values`) are valid only
 * during the call. A callback cannot end the request or answer an exception: a device-wide
 * access hook (elk_device_set_access_hook()) may veto the whole request before the point side
 * runs, and only a failing action (an `on-read`/`on-write` config form) can still fail it with
 * exception 04.
 *
 * @param user Pointer given to elk_point_on_read()/elk_point_on_write(), or set in
 *        elk_point_t::on_read_user / elk_point_t::on_write_user.
 * @param ctx Context.
 * @param device Name of the device.
 * @param access The access: `kind` is ELK_ACCESS_READ before the table value of the point is
 *        served, ELK_ACCESS_WRITE after a write that touches the point was applied (`values`
 *        the registers stored); `space`, `address`, `count` and `function_code` describe the
 *        request range, with `target` ELK_TARGET_TABLE. The range may extend past the point:
 *        a read of ten registers around the point calls the callback once, for the point.
 */
typedef void (*elk_point_fn)(void* user, elk_t* ctx, const char* device, const elk_access_t* access);
/** @brief A running endpoint: one transport serving the devices of a context. */

#ifdef __cplusplus
extern "C" {
#endif

/* Windows: the library build exports (ELK_BUILD); DLL users define ELK_DLL to import; a static
 * library user defines neither. */
#if defined(_WIN32) && defined(ELK_BUILD)
#define ELK_API __declspec(dllexport)
#elif defined(_WIN32) && defined(ELK_DLL)
#define ELK_API __declspec(dllimport)
#elif defined(_WIN32)
#define ELK_API
#else
#define ELK_API __attribute__((visibility("default")))
#endif

#define ELK_VERSION_MAJOR	0
#define ELK_VERSION_MINOR	0
#define ELK_VERSION_PATCH	1

/**
 * @brief Returns the library version.
 * @return "major.minor.patch", the same as the ELK_VERSION_* macros.
 */
ELK_API const char*	elk_version(void);

/**
 * @brief Maximum number of devices in one context.
 */
#define ELK_MAX_DEVICES	16
#define ELK_MAX_ENDPOINTS	8	/**< Maximum number of endpoints in one context. */
#define ELK_MAX_REMOTES	8	/**< Maximum number of remotes in one context. */
#define ELK_MAX_POINTS	8192	/**< Maximum number of points of one device. */

/* ---- Context ---- */

/**
 * @brief Creates an empty context.
 * @param out Receives the context, or NULL on failure.
 * @return ELK_OK, or ELK_ERR_NOMEM if its memory cannot be mapped (the message is
 *         elk_last_error(NULL)).
 */
ELK_API elk_result_t	elk_create(elk_t** out);

/**
 * @brief Closes every endpoint of the context and releases all its memory, devices included.
 * @param ctx Context to destroy; NULL is ignored.
 */
ELK_API void		elk_destroy(elk_t* ctx);

/**
 * @brief Result of every fallible call: the one result code of the whole library.
 *
 * Every layer of elk reports its failures with these values, so the code a call returns is the
 * precise reason, whatever part of the library it comes from; elk_result_name() names it and
 * elk_last_error() gives the text. Handle the codes you expect and leave the rest to a default
 * case. The `elk` binary maps ELK_ERR_SERIAL to exit status 1 and ELK_ERR_LISTEN to 2. A
 * TLS setup failure is also logged at WARN, like the transports log their own start-up errors.
 */
enum elk_result_t
{
	ELK_OK,		/**< no error */
	ELK_ERR_INVALID,	/**< bad argument or options, no devices, or a limit reached */
	ELK_ERR_SERIAL,	/**< the serial device or PTY could not be opened */
	ELK_ERR_LISTEN,	/**< the listener could not start (port in use) or TLS setup failed */
	ELK_ERR_CONFIG,	/**< a config file could not be read or is invalid */
	ELK_ERR_UNSUPPORTED,	/**< not in this build or on this platform: config support, TLS, serial lines */
	ELK_ERR_NOMEM,	/**< the memory is exhausted (an arena, or the output buffer of elk_decode_frame()) */
	ELK_ERR_IO,		/**< connect, send, receive or wait failed, or the peer closed the connection */
	ELK_ERR_TIMEOUT,	/**< no reply within the timeout (after the retries) */
	ELK_ERR_EXCEPTION,	/**< the server answered with a Modbus exception, see elk_client_last_exception() */
	ELK_ERR_FRAME,	/**< malformed reply, or one that does not answer the request; elk_decode_frame(): the frame is malformed (its text is still written) */
	ELK_PENDING,		/**< not an error: a stepwise operation is not finished yet (internal; no public call returns it) */
	ELK_ERR_NO_VALUE,	/**< the server holds no value for the target: an MQTT topic with no retained message (appended after ELK_PENDING so the earlier values stay stable) */
};

/**
 * @brief Name of a result code, e.g. "ELK_ERR_TIMEOUT", for logs and bug reports.
 * @param result Any value.
 * @return The constant's name, or "ELK_RESULT_UNKNOWN" for a value out of range.
 */
ELK_API const char*	elk_result_name(elk_result_t result);

/**
 * @brief Message of the most recent failed call on a context.
 *
 * Every failing call that takes the context (or a device of it) overwrites it; a successful call
 * leaves it unchanged. The pointer stays valid until the next failing call on @p ctx or
 * elk_destroy(). The failing call returns the code; this gives the text.
 *
 * @param ctx Context; NULL gives the message of the last failed elk_probe() or
 *        elk_client_open() or elk_create() of the calling thread.
 * @return The message, "" if nothing failed yet.
 */
ELK_API const char*	elk_last_error(const elk_t* ctx);

/** @brief Where elk_load_config() reads the config from. */
enum elk_config_source_t
{
	ELK_CONFIG_FILE,	/**< the third argument is the path of a config file */
	ELK_CONFIG_TEXT,	/**< the third argument is the config text itself, e.g. an editor buffer */
};

/**
 * @brief Loads a config into the context.
 *
 * Adds the config's devices and remembers its (endpoint ...) section for
 * elk_endpoint_create_from_config(). On failure (bad config, too many devices, a unit id that
 * already exists) the context is unchanged. A later call replaces the remembered endpoint section.
 * The text is read as data, never evaluated. See docs/user/config/format.md.
 *
 * @param ctx Context.
 * @param source Whether @p path_or_text is a file path or the config text.
 * @param path_or_text Config file path, or NUL-terminated Scheme config text.
 * @return ELK_OK, ELK_ERR_CONFIG for a bad config, an unreadable file, too many devices or a unit
 *         id already in use, ELK_ERR_INVALID for a NULL argument or an unknown @p source,
 *         ELK_ERR_NOMEM, or ELK_ERR_UNSUPPORTED in a build without config support. The message is
 *         in elk_last_error(); one about a form starts with `PATH:LINE: ` for a file and
 *         `line LINE: ` for text (the line of the innermost form at fault).
 */
ELK_API elk_result_t	elk_load_config(elk_t* ctx, elk_config_source_t source, const char* path_or_text);

/* ---- Devices ---- */

/** @brief The four Modbus data tables. */
enum elk_space_t
{
	ELK_COIL,		/**< read/write bit     (FC 01, 05, 15) */
	ELK_DISCRETE,	/**< read-only bit      (FC 02)         */
	ELK_INPUT,		/**< read-only 16 bits  (FC 04)         */
	ELK_HOLDING,		/**< read/write 16 bits (FC 03, 06, 16) */
	ELK_SPACE_COUNT,	/**< number of tables */
};

/**
 * @brief How a number is stored in 16-bit registers.
 *
 * Use ELK_TYPE_BOOL for coils and discrete inputs, and only for them. The 32-bit types use
 * two registers and the 64-bit types four. ELK_TYPE_STRING is text: `length` registers of two
 * ASCII bytes each, holding or input tables only, static only. Values are doubles inside the
 * library, so 64-bit integers above 2^53 lose precision through elk_device_get_value() and
 * ramps; raw register access is exact. New types are appended, so values stay stable.
 */
enum elk_value_type_t
{
	ELK_TYPE_U16,
	ELK_TYPE_S16,
	ELK_TYPE_U32,
	ELK_TYPE_S32,
	ELK_TYPE_F32,
	ELK_TYPE_BOOL,
	ELK_TYPE_U64,
	ELK_TYPE_S64,
	ELK_TYPE_F64,
	ELK_TYPE_STRING,
	ELK_TYPE_MASK = 0xFF,	/**< the bits of `elk_point_t.type` that hold the type */
	ELK_RANGED = 0x100,	/**< flag, ORed into `elk_point_t.type`: the point has a range, see elk_point_t */
};

/** @brief For 32- and 64-bit values: which register holds the most significant part. */
enum elk_word_order_t
{
	ELK_WORDS_HIGH_FIRST,
	ELK_WORDS_LOW_FIRST,
};

/** @brief Whether the two bytes inside every register of a point are swapped. */
enum elk_byte_order_t
{
	ELK_BYTES_BIG,	/**< high byte first, as on the wire */
	ELK_BYTES_LITTLE,	/**< bytes swapped inside every register */
};

/** @brief How a point's value behaves over time. */
enum elk_point_kind_t
{
	ELK_POINT_STATIC,	/**< `value` until a client writes another one */
	ELK_POINT_RAMP,	/**< follows `ramp` over time (registers only) */
	ELK_POINT_CLOCK,	/**< shows `clock_field` of the wall clock (integer registers only) */
	ELK_POINT_MODEL,	/**< a static value with noise or degradation; reported by elk_point_info() only */
	ELK_POINT_MACHINE,	/**< driven by a machine; reported by elk_point_info() only */
	ELK_POINT_SINE,	/**< follows `sine` over time (registers only) */
	ELK_POINT_LAG,	/**< follows `lag`, a first-order lag towards a goal (registers only) */
};

/** @brief Which wall-clock value a ELK_POINT_CLOCK point shows. */
enum elk_clock_field_t
{
	ELK_CLOCK_YEAR,
	ELK_CLOCK_MONTH,	/**< 1-12 */
	ELK_CLOCK_DAY,	/**< 1-31 */
	ELK_CLOCK_WEEKDAY,	/**< ISO: Monday 1 ... Sunday 7 */
	ELK_CLOCK_HOUR,
	ELK_CLOCK_MINUTE,
	ELK_CLOCK_SECOND,
	ELK_CLOCK_UNIX,	/**< seconds since the epoch, always UTC; needs a 32-bit or wider type */
};

/** @brief What a ramp does when it reaches its end. */
enum elk_ramp_mode_t
{
	ELK_RAMP_WRAP,	/**< jump back to `from` */
	ELK_RAMP_BOUNCE,	/**< turn around and walk back */
	ELK_RAMP_HOLD,	/**< stay on the last value */
};

/** @brief A protocol that addresses devices and points. The zero value is no protocol, so a zeroed elk_id_t is no id. */
enum elk_protocol_t
{
	ELK_PROTOCOL_NONE,	/**< no id: the entry is ignored */
	ELK_PROTOCOL_MODBUS,	/**< a Modbus unit id (device) or table and address (point) */
	ELK_PROTOCOL_MQTT,	/**< an MQTT topic prefix (device) or topic (point) */
	ELK_PROTOCOL_COUNT,	/**< number of protocols, and the length of every array of ids */
};

/**
 * @brief The id of a device or a point in one protocol.
 *
 * `protocol` says which members count; a zeroed value has ELK_PROTOCOL_NONE and is no id. A device or
 * a point holds an array of ELK_PROTOCOL_COUNT of them: one entry per protocol, in any order, and
 * the entries with ELK_PROTOCOL_NONE are unused. A device with no ELK_PROTOCOL_MODBUS entry has no unit id: it
 * simulates, and no Modbus endpoint can serve it. A point with none has no Modbus mapping: it keeps
 * its value in itself, address-based reads and writes and Modbus clients cannot reach it, and
 * elk_device_get_value() and elk_device_set_value() are how to use it. Build the entries with
 * ELK_MODBUS_UNIT(), ELK_MODBUS_POINT() and ELK_MQTT().
 */
struct elk_id_t
{
	elk_protocol_t	protocol;	/**< which protocol this is the id in; ELK_PROTOCOL_NONE: no id */
	elk_space_t	space;		/**< ELK_PROTOCOL_MODBUS, point: the table */
	uint32_t	address;	/**< ELK_PROTOCOL_MODBUS: the first address of a point, below 65536, or
					     the unit id of a device, 0-255 */
	const char*	mqtt;		/**< ELK_PROTOCOL_MQTT: device: topic prefix of its points; point: topic
					     relative to that prefix */
};

/** @brief The Modbus id of a device: its unit id, 0-255. */
#define ELK_MODBUS_UNIT(unit)		((elk_id_t){ .protocol = ELK_PROTOCOL_MODBUS, .address = (unit) })
/** @brief The Modbus id of a point: the table and the first address. */
#define ELK_MODBUS_POINT(table, first)	((elk_id_t){ .protocol = ELK_PROTOCOL_MODBUS, .space = (table), .address = (first) })
/** @brief The MQTT id of a device (the topic prefix) or of a point (the topic). */
#define ELK_MQTT(text)			((elk_id_t){ .protocol = ELK_PROTOCOL_MQTT, .mqtt = (text) })

/**
 * @brief The address of a function in each protocol; a zero member means the protocol does not
 *        reach the function. A new protocol adds a member.
 */
struct elk_function_ids_t
{
	uint8_t		modbus;	/**< user-defined function code, 1-127 and not one elk implements */
};

/** @brief A struct of the limits and start value of a ranged point, for the member of elk_range_t of type T. */
#define ELK_LIMITS(T) struct { T min, max, start; }

/**
 * @brief The number or bit of a value: the member that matches its `elk_value_type_t`.
 *
 * It is what a point holds as its start value (elk_point_t::value) and what a device, a client or a
 * remote moves (elk_value_t). Set and read only the member of the type; a string has none.
 */
union elk_scalar_t
{
	uint64_t	as_u64;		/**< ELK_TYPE_U64 */
	int64_t		as_s64;		/**< ELK_TYPE_S64 */
	double		as_f64;		/**< ELK_TYPE_F64 */
	uint32_t	as_u32;		/**< ELK_TYPE_U32 */
	int32_t		as_s32;		/**< ELK_TYPE_S32 */
	float		as_f32;		/**< ELK_TYPE_F32 */
	uint16_t	as_u16;		/**< ELK_TYPE_U16 */
	int16_t		as_s16;		/**< ELK_TYPE_S16 */
	bool		as_bool;	/**< ELK_TYPE_BOOL: coils and discrete inputs */
};

/**
 * @brief One value of a point: a type, the scalar of that type, or text. The one way a value goes
 *        in or out of a device (elk_device_get_value() and the other `elk_device_*_value()` calls).
 *
 * `type` is an elk_value_type_t (the ELK_RANGED flag is ignored). On a read it is the type of the
 * point and the member of `value` that matches it is set; for a string point (ELK_TYPE_STRING) the
 * caller sets `text` and `text_size` first and the text is written to `text`, NUL-terminated. On a
 * write a bit point takes a bool or any number (nonzero is on), a numeric point takes a number of
 * any numeric type that fits it, a string point takes text (`text`; `text_size` is ignored). Values
 * are doubles inside the library, so an integer above 2^53 is refused on a write and rounded on a
 * read.
 */
struct elk_value_t
{
	elk_value_type_t	type;		/**< which member of `value` holds the value, or ELK_TYPE_STRING */
	elk_scalar_t		value;		/**< the number or bit; not used for text */
	char*			text;		/**< ELK_TYPE_STRING: the text; a buffer of the caller on a read */
	size_t			text_size;	/**< ELK_TYPE_STRING, read: size of `text` (2 * length + 1 holds any text) */
};

/** @brief An elk_value_t holding a bit, for a write: `elk_device_set_value(ctx, "device", "point", &ELK_BOOL(true))`. */
#define ELK_BOOL(v)	((elk_value_t){ .type = ELK_TYPE_BOOL, .value = { .as_bool = (v) } })
/** @brief An elk_value_t holding a u16. */
#define ELK_U16(v)	((elk_value_t){ .type = ELK_TYPE_U16, .value = { .as_u16 = (v) } })
/** @brief An elk_value_t holding an s16. */
#define ELK_S16(v)	((elk_value_t){ .type = ELK_TYPE_S16, .value = { .as_s16 = (v) } })
/** @brief An elk_value_t holding a u32. */
#define ELK_U32(v)	((elk_value_t){ .type = ELK_TYPE_U32, .value = { .as_u32 = (v) } })
/** @brief An elk_value_t holding an s32. */
#define ELK_S32(v)	((elk_value_t){ .type = ELK_TYPE_S32, .value = { .as_s32 = (v) } })
/** @brief An elk_value_t holding a float32. */
#define ELK_F32(v)	((elk_value_t){ .type = ELK_TYPE_F32, .value = { .as_f32 = (v) } })
/** @brief An elk_value_t holding a u64. */
#define ELK_U64(v)	((elk_value_t){ .type = ELK_TYPE_U64, .value = { .as_u64 = (v) } })
/** @brief An elk_value_t holding an s64. */
#define ELK_S64(v)	((elk_value_t){ .type = ELK_TYPE_S64, .value = { .as_s64 = (v) } })
/** @brief An elk_value_t holding a float64. */
#define ELK_F64(v)	((elk_value_t){ .type = ELK_TYPE_F64, .value = { .as_f64 = (v) } })
/** @brief An elk_value_t holding text, for a write. */
#define ELK_TEXT(s)	((elk_value_t){ .type = ELK_TYPE_STRING, .text = (char*)(s) })

/**
 * @brief The limits and start value of a ranged point, in the member that matches its type.
 *
 * `min <= start <= max` is checked for a static point; a ramp, sine or lag point has its own start,
 * `start` is ignored there, and its ramp bounds, sine `offset +- amplitude`, lag `initial` and
 * constant lag goal must lie inside `min`..`max`.
 */
union elk_range_t
{
	ELK_LIMITS(uint64_t)	as_u64;	/**< ELK_TYPE_U64 */
	ELK_LIMITS(int64_t)	as_s64;	/**< ELK_TYPE_S64 */
	ELK_LIMITS(double)	as_f64;	/**< ELK_TYPE_F64 */
	ELK_LIMITS(uint32_t)	as_u32;	/**< ELK_TYPE_U32 */
	ELK_LIMITS(int32_t)	as_s32;	/**< ELK_TYPE_S32 */
	ELK_LIMITS(float)	as_f32;	/**< ELK_TYPE_F32 */
	ELK_LIMITS(uint16_t)	as_u16;	/**< ELK_TYPE_U16 */
	ELK_LIMITS(int16_t)	as_s16;	/**< ELK_TYPE_S16 */
};

/**
 * @brief One data point.
 *
 * Zero-initialise it, then set the fields you need: a zeroed point is a static 0 of type U16
 * with no id, so it keeps its value in itself; give it a Modbus id (`ids`) to map it, and set `type` for any
 * space but holding/input. A point occupies 1
 * address, 2 for 32-bit types, 4 for 64-bit types and `length` for strings. Addresses may not
 * overlap and must fit below 65536. Fields were appended over time (`byte_order`, `length`,
 * `text`, `read_only`, `clock_*`, `on_read`/`on_write`), so code built against an older header
 * keeps working when it zero-initialises the struct.
 *
 * Register layout of a 32-bit value 0x0A0B0C0D (64-bit types extend the same rule), by
 * `word_order` and `byte_order`:
 *
 * | word_order | byte_order | registers (low address first) | name |
 * |---|---|---|---|
 * | ELK_WORDS_HIGH_FIRST | ELK_BYTES_BIG | 0x0A0B 0x0C0D | ABCD |
 * | ELK_WORDS_LOW_FIRST | ELK_BYTES_BIG | 0x0C0D 0x0A0B | CDAB |
 * | ELK_WORDS_HIGH_FIRST | ELK_BYTES_LITTLE | 0x0B0A 0x0D0C | BADC |
 * | ELK_WORDS_LOW_FIRST | ELK_BYTES_LITTLE | 0x0D0C 0x0B0A | DCBA |
 *
 * A string point has `length` registers of two ASCII bytes each, holding or input table only;
 * read and replace it with elk_device_get_value() and elk_device_set_value(). `read_only`
 * makes every Modbus write that touches the point fail with exception 02, like a point
 * without the `writable` flag in a config.
 */
struct elk_point_t
{
	elk_id_t		ids[ELK_PROTOCOL_COUNT];	/**< the ids of the point, one per protocol: its Modbus
						     table and address (ELK_MODBUS_POINT()) and its MQTT topic
						     (ELK_MQTT()); none is an unmapped point */
	elk_value_type_t	type;		/**< register encoding; OR in ELK_RANGED to give the point a range
						     (`.type = ELK_TYPE_U16 | ELK_RANGED`), see `range` */
	elk_word_order_t	word_order;	/**< 32- and 64-bit types only */
	elk_point_kind_t	kind;		/**< static, ramp, sine, lag or clock; noise and degradation
						     apply to the first four */
	elk_scalar_t		value;		/**< ELK_POINT_STATIC, not ranged: the start value, in the member that
						     matches `type` (a string uses `text`) */
	elk_range_t		range;		/**< ELK_RANGED: the start value and the limits, in the member that
						     matches `type`; `value` is ignored */
	/** @brief Ramp parameters, used when `kind` is ELK_POINT_RAMP. */
	struct
	{
		double			from, to;	/**< start and end values */
		double			step;		/**< > 0; the direction comes from from/to */
		uint32_t		every_ms;	/**< > 0 */
		elk_ramp_mode_t	mode;		/**< what happens at the end */
	} ramp;					/**< ELK_POINT_RAMP */
	elk_byte_order_t	byte_order;	/**< swaps the bytes of every register; not for bits */
	uint32_t		length;		/**< ELK_TYPE_STRING: registers, 1 to 123 */
	const char*		text;		/**< ELK_TYPE_STRING: initial text, at most 2*length bytes,
						     NUL padded; copied; NULL means empty */
	bool			read_only;	/**< coils and holding registers only: Modbus writes are
						     refused with exception 02; elk_device_write() and
						     the set_value calls still work */
	elk_clock_field_t	clock_field;	/**< ELK_POINT_CLOCK: the wall-clock value shown */
	bool			clock_utc;	/**< ELK_POINT_CLOCK: UTC instead of local time */
	const char*		note;		/**< short human note shown next to the point in the register
						     view and the web UI; at most 127 bytes, copied; NULL or
						     empty means none; elk_point_info() returns it */
	const char*		unit;	/**< unit of the value, such as "degC" or "bar"; at
						     most 15 bytes, copied; NULL or empty means none. Metadata
						     only: it changes no value. Numeric points only (an error on
						     bool, string and clock points); elk_point_info() returns it */
	/** @brief Sine parameters, used when `kind` is ELK_POINT_SINE: `offset + amplitude * sin(2 pi t / period + phase)`. */
	struct
	{
		double			offset;		/**< centre value; finite */
		double			amplitude;	/**< peak distance from the centre; finite */
		uint32_t		period_ms;	/**< milliseconds per cycle, 1 to 86400000 */
		double			phase_deg;	/**< starting angle in degrees; finite */
	} sine;					/**< ELK_POINT_SINE */
	/**
	 * @brief Lag parameters, used when `kind` is ELK_POINT_LAG.
	 *
	 * The value closes 63% of the distance to `gain * target + offset` every `tau_ms`. The target is
	 * the constant `target`, or the current value of the point called `target_point` when that is
	 * not NULL (a bit point counts as 0 or 1). The followed point must be a mapped point that the
	 * device already has (elk_device_add_point() fails otherwise) and cannot be the point itself.
	 * elk_point_info() reports the name of the followed point, owned by the library.
	 */
	struct
	{
		const char*		target_point;	/**< name of the point to follow; NULL for the constant `target` */
		double			target;		/**< constant goal, used when `target_point` is NULL */
		uint32_t		tau_ms;		/**< time constant, 1 to 86400000 */
		bool			has_initial;	/**< start at `initial` instead of at the goal */
		double			initial;	/**< value at start and after a restart; finite */
		double			gain;		/**< multiplier of the target; 0 means 1 */
		double			offset;		/**< added to `gain * target` */
	} lag;					/**< ELK_POINT_LAG */
	/**
	 * @brief Noise added to a static, ramp, sine or lag value (registers only).
	 *
	 * Off while `amplitude` is 0. The sample is a fixed function of the unit id, the point's position
	 * and the time, so it is reproducible and ignores the endpoint seed.
	 */
	struct
	{
		double			amplitude;	/**< uniform: +-amplitude; gaussian: standard deviation, limited
							     to +-4 times it; 0 or more */
		uint32_t		every_ms;	/**< a new sample every this many ms, 1 to 86400000; 0 means 1000 */
		bool			gaussian;	/**< gaussian instead of uniform */
	} noise;
	/**
	 * @brief Sensor ageing on a static, ramp, sine or lag value; times are ms since the device
	 *        started, so a restart repairs it.
	 *
	 * Off while no effect is set: `drift_per_hour`, `noise_growth_per_hour`, `has_stuck`, `has_fail`.
	 * Coils and discrete inputs (static only) support `stuck` and `fail` only.
	 */
	struct
	{
		uint32_t		after_ms;	/**< drift and noise growth start here */
		double			drift_per_hour;	/**< added to the value per hour after `after_ms`; finite */
		double			noise_growth_per_hour;	/**< added to the noise amplitude per hour after
								     `after_ms`; 0 or more */
		bool			has_stuck;	/**< the value freezes from `stuck_after_ms` on */
		uint32_t		stuck_after_ms;
		bool			has_fail;	/**< reads of the point answer exception 04 from `fail_after_ms` on */
		uint32_t		fail_after_ms;
	} degradation;
	elk_point_fn	on_read;	/**< runs when a Modbus client reads the point, before the
						    table value is served; NULL (default) for none; see
						    elk_point_on_read(); needs a Modbus mapping */
	void*		on_read_user;	/**< passed back to `on_read` */
	elk_point_fn	on_write;	/**< runs after a Modbus client write that touches the point
						    was applied, before the response is sent; NULL (default)
						    for none; see elk_point_on_write(); needs a Modbus mapping */
	void*		on_write_user;	/**< passed back to `on_write` */
	const char*	name;		/**< point name: 1 to 63 lowercase letters, digits or '-',
						    copied; required, and unique on the device;
						    elk_device_add_point() fails without it */
	bool		readable;	/**< a mapped point answers Modbus client reads (FC 01-04);
						    default (and forced for unmapped points) false: client
						    reads of its address answer exception 02; host reads
						    through the elk_device_* calls always work */
};
#undef ELK_LIMITS

/**
 * @brief Adds a device to the context: its ids, points and everything else of an elk_device_options_t.
 *
 * It is the one way a device is made: elk_build() adds every device of its description with it.
 * Points support static values, ramps, sine waves, lags, noise, degradation and wall-clock fields;
 * faults come from `faults` or elk_device_set_fault(). Machines and point actions are config forms
 * (elk_load_config()); a program gets the same effects with device hooks
 * (elk_device_set_access_hook(), elk_device_set_written_hook()) or per-point callbacks
 * (elk_point_t::on_read, elk_point_on_write()), and runs its own step loop. Code-built and loaded
 * devices can be mixed in one context, which holds up to ELK_MAX_DEVICES devices.
 *
 * What a device holds can also be added later, by the name of the device: elk_device_add_point(),
 * elk_device_add_function(), elk_device_add_file_record() and the other `elk_device_add_*` calls take
 * the same structs the options point to. A device with only a name and ids is a valid start.
 *
 * Two devices may use one unit id only when they are assigned to different endpoints
 * (`endpoints`, elk_device_add_endpoint()); elk_endpoint_create() and elk_device_add_endpoint()
 * fail when two devices of one endpoint have the same id. `gateway` names a remote that must exist
 * already (elk_context_add_remote()). A fault in `faults` is checked against the endpoints that serve
 * the device when it is added (none yet when `endpoints` names ones not created); elk_device_set_fault()
 * checks it again once they exist.
 *
 * The call is all or nothing: when it fails the device is not in the context.
 *
 * @param ctx Context.
 * @param device The device: `name` (1 to 63 lowercase letters, digits or '-', unique in the context; required),
 *        `ids` (at most one per protocol: ELK_MODBUS_UNIT() is the Modbus unit id, 0-255, and a device without
 *        one simulates, and no endpoint can serve it until it has one; ELK_MQTT() the MQTT topic prefix) and the
 *        rest as documented at elk_device_options_t. Everything is copied.
 * @return ELK_OK, ELK_ERR_INVALID for NULL options, an invalid id list (a protocol out of range or given
 *         twice, a unit id above 255, an invalid or too long MQTT prefix), a name that is missing, too long or
 *         has other characters, a name another device already has, ELK_MAX_DEVICES reached, or any
 *         invalid member of the options (the message names it, as `devices[NAME].points[NAME]`), or ELK_ERR_NOMEM.
 *         The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_add_device(elk_t* ctx, const elk_device_options_t* device);

/**
 * @brief Removes a device from its context.
 *
 * Every pointer taken from the device (for example from elk_point_info()) is invalid
 * afterwards; elk_list() no longer lists it and the devices after it move up one position.
 * Its name can be used again. Its unit id and MQTT prefix can be used again. Queued
 * reads of remotes that would store into it are dropped, and the MQTT publisher stops publishing
 * its points. The next elk_add_device() reuses its memory, so adding and removing devices
 * again and again does not grow the context; only the strings its points copied stay until
 * elk_destroy(). Because the same pointer may come back as a new device, drop the old one.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown (or already removed) device, or while an endpoint
 *         still serves it (remove the endpoint first with elk_remove_endpoint()). The message is
 *         in elk_last_error().
 */
ELK_API elk_result_t	elk_remove_device(elk_t* ctx, const char* device);

/**
 * @brief Assigns the device to the endpoint with the given id.
 *
 * An endpoint created with that `id` serves the device. Call it again to serve the device from
 * several endpoints. Only endpoints
 * created afterwards are affected. Two devices with the same unit id cannot share an endpoint.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param id Endpoint id, 1 to 31 bytes; copied. At most 8 endpoints per device.
 * @return ELK_OK (also when already assigned), or ELK_ERR_INVALID for an empty or too long
 *         id, too many endpoints or a unit id already used by a device of that endpoint; the
 *         message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_add_endpoint(elk_t* ctx, const char* device, const char* id);

/**
 * @brief Drops the assignment of the device to the endpoint with the given id.
 *
 * The next endpoint created with that `id` no longer serves the device, and the devices after the
 * dropped id move up one position in elk_device_endpoint_at(). The device and the endpoint stay.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param id Endpoint id.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument, an id the device is not assigned to, or
 *         while an open endpoint with that id serves the device (remove the endpoint first with
 *         elk_remove_endpoint()). The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_remove_endpoint(elk_t* ctx, const char* device, const char* id);

/**
 * @brief Returns the id of an endpoint the device is assigned to.
 * @param ctx Context.
 * @param device Name of the device.
 * @param index Position in the order of elk_device_add_endpoint() calls (or of the config's
 *        `(endpoints ...)`; a config with one named endpoint assigns it to every device that lists none).
 * @return The id, borrowed from the device, or NULL when @p index is out of range; a device that
 *         lists no endpoint has none and is served by no endpoint.
 */
ELK_API const char*	elk_device_endpoint_at(elk_t* ctx, const char* device, size_t index);

/**
 * @brief The caller's buffer for elk_list(), and how many names exist.
 *
 * Set `names` and `cap` before the call; `count` is the result.
 */
struct elk_list_t
{
	const char**	names;		/**< in: an array of @p cap pointers, filled with the first `min(count, cap)` names (borrowed from the context) */
	size_t		cap;		/**< in: how many pointers `names` has; 0 only counts */
	size_t		count;		/**< out: how many names exist, also above @p cap, so a caller can retry with a larger array */
};

/**
 * @brief Lists the names of the objects of one kind.
 *
 * `ELK_OBJECT_DEVICE` with a NULL @p of lists every device, in the order they were added (the
 * devices of a config keep file order). `ELK_OBJECT_POINT` and `ELK_OBJECT_CUSTOM_FAULT` list what
 * a device has, @p of being its name, points in definition order and custom faults in installation
 * order. A name stays valid until its object is removed; the order
 * is not a promise, and removing an object moves the ones after it up. A short buffer is not
 * an error: `out->count` says how many there are.
 *
 * @param ctx Context.
 * @param what The kind to list.
 * @param of NULL to list the whole context.
 * @param out The buffer and the count.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument, a kind or scope that cannot be listed, or
 *         a NULL `out->names` with a non-zero `cap`. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_list(elk_t* ctx, elk_object_kind_t what, const char* of, elk_list_t* out);

/** @brief Fault kinds a device can have (see docs/user/config/faults/fault.md). */
enum elk_fault_kind_t
{
	ELK_FAULT_DELAY,
	ELK_FAULT_DROP,
	ELK_FAULT_ERROR,
	ELK_FAULT_CORRUPT,
	ELK_FAULT_DISCONNECT,
	ELK_FAULT_RESTART,
	ELK_FAULT_SENSOR_DISCONNECT,
	ELK_FAULT_KIND_COUNT,
};

/** @brief How a corrupt fault damages the response. */
enum elk_corrupt_mode_t
{
	ELK_CORRUPT_PDU,		/**< flip one byte of the response PDU */
	ELK_CORRUPT_REGISTER,	/**< flip one register value before it is encoded */
	ELK_CORRUPT_CHECKSUM,	/**< damage the CRC or LRC (serial and RTU/ASCII-over-IP modes only) */
};

/** @brief Maximum number of steps in a fault schedule. */
#define ELK_FAULT_MAX_STEPS	8

/**
 * @brief One fault, the same options as a config `(fault ...)` form.
 *
 * A zeroed struct is the default: every response (`percent` 0 means 100), corrupt mode pdu, no
 * schedule. A fault fires on `percent` of the
 * responses, or by a fixed schedule when `schedule_count` is not 0 (then `percent` must be 0): the
 * first step starts `after_ms` after the device started (or last restarted), fires for `count`
 * consecutive requests, and every later step starts `after_ms` after the request that completed the
 * previous one.
 */
struct elk_fault_t
{
	uint32_t		percent;	/**< chance per request, 1 to 100; 0 = 100 (0 with a schedule) */
	uint32_t		delay_ms;	/**< ELK_FAULT_DELAY: 1 to 60000, required; ELK_FAULT_RESTART of an endpoint (elk_endpoint_set_fault()): the down time, 0 to 60000, 0 = reopen at the next step */
	uint8_t			code;		/**< ELK_FAULT_ERROR only: 1-8, 10 or 11; 0 = the protocol default (Modbus: 04) */
	elk_corrupt_mode_t	mode;		/**< ELK_FAULT_CORRUPT only; ignored by other kinds */
	uint32_t		schedule_count;	/**< 0 (use percent) to ELK_FAULT_MAX_STEPS */
	/** @brief One step of the schedule. */
	struct
	{
		uint32_t	after_ms;	/**< wait before the step, 0 to 86400000 */
		uint32_t	count;		/**< consecutive requests the step affects, 1 to 1000000 */
	} schedule[ELK_FAULT_MAX_STEPS];
};

/**
 * @brief A snapshot of what a device is made of.
 *
 * Points are counted per address space (index with elk_space_t); faults are indexed by
 * elk_fault_kind_t and only those configured on the device itself are listed. A fault fires
 * on `percent` of the responses, or by a fixed schedule when `scheduled` is set (percent is
 * then meaningless). delay_ms is set for ELK_FAULT_DELAY and code for
 * ELK_FAULT_ERROR. Faults come from a config (elk_load_config()) or from elk_device_set_fault(). Functions
 * come from the config or from elk_device_add_function().
 */
struct elk_device_info_t
{
	const char*	name;			/**< borrowed from the device */
	elk_id_t	ids[ELK_PROTOCOL_COUNT];	/**< the ids of the device, in elk_protocol_t order: its Modbus unit id when it
							     has one, then its MQTT topic prefix when it has one */
	bool		any_unit;		/**< also answers every unit id no other device has */
	uint32_t	point_count[ELK_SPACE_COUNT];	/**< points per elk_space_t */
	/** @brief One fault slot of the device. */
	struct
	{
		bool		present;	/**< the fault is configured */
		bool		scheduled;	/**< fires by schedule, not by percent */
		uint32_t	percent;	/**< share of responses, 0-100 */
		uint32_t	delay_ms;	/**< ELK_FAULT_DELAY only */
		uint8_t		code;		/**< ELK_FAULT_ERROR only */
	} faults[ELK_FAULT_KIND_COUNT];	/**< indexed by elk_fault_kind_t */
	uint32_t	function_count;		/**< functions, from (function ...) or elk_device_add_function() */
	/** @brief One function of the device. */
	struct
	{
		const char*	name;		/**< borrowed */
		elk_function_ids_t id;		/**< the function's address in each protocol */
	} functions[8];
	const char*	gateway;		/**< name of the remote the device forwards every request to (elk_device_set_gateway()); NULL for an ordinary device; borrowed */
	uint8_t		gateway_unit;		/**< unit id sent to that remote; 0 = the unit of each request */
};

/** @brief One point action (`on-read` or `on-write`) of a device, from a config file. */
struct elk_action_t
{
	elk_space_t	space;		/**< table of the attached point */
	uint32_t	address;	/**< address of the attached point */
	bool		on_write;	/**< runs after a client write instead of before a client read */
	const char*	name;		/**< borrowed; the define-action name, "" for an inline body */
	uint32_t	param_count;	/**< parameters of the action (at most 16) */
	/** @brief One parameter with its current value. */
	struct
	{
		const char*	name;	/**< borrowed */
		bool		is_bool;	/**< `flag` is the value, otherwise `number` */
		bool		flag;
		double		number;
	} params[16];
};

/**
 * @brief Describes the point action at an index of the device's actions.
 *
 * Actions come only from a config file (`on-read` and `on-write` point options) and are ordered
 * by space, address, then read before write.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param index Position of the action.
 * @param out Receives the description.
 * @return false if @p dev or @p out is NULL or @p index is past the last action.
 */
ELK_API bool		elk_device_action_at(elk_t* ctx, const char* device, uint32_t index,
						elk_action_t* out);

/**
 * @brief Changes a parameter of a point action; the new value is used from the next run.
 *
 * Parameters are read-only to the action itself. A boolean parameter takes exactly 0 or 1; a
 * number parameter takes any finite number. A device restart keeps the current value.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Name of the point the action is attached to.
 * @param on_write false for the `on-read` action of the point, true for its `on-write` action.
 * @param name Parameter name.
 * @param value New value.
 * @return ELK_OK, or ELK_ERR_INVALID when no such action or parameter exists or the value
 *         does not fit the parameter. The message is in elk_last_error() of the device's
 *         context.
 */
ELK_API elk_result_t	elk_device_set_action_param(elk_t* ctx, const char* device, const char* point,
							      bool on_write, const char* name, double value);

/**
 * @brief Reads the current value of a point action parameter (a boolean reads back 0 or 1).
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Name of the point the action is attached to.
 * @param on_write false for the `on-read` action, true for the `on-write` action.
 * @param name Parameter name.
 * @param out Receives the value.
 * @return ELK_OK, or ELK_ERR_INVALID when no such action or parameter exists. The message
 *         is in elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_device_get_action_param(elk_t* ctx, const char* device, const char* point,
							      bool on_write, const char* name, double* out);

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
ELK_API elk_result_t	elk_device_set_any_unit(elk_t* ctx, const char* device, bool on);

/**
 * @brief Makes a device a gateway to one remote: every request it receives, of any function code,
 *        is forwarded as is to the remote and the remote's reply goes back to the client.
 *
 * @p remote is a remote of the device's context (elk_context_add_remote() or a config). The
 * endpoint never blocks: the client's connection waits for the reply, other clients are served
 * meanwhile. The device's faults apply to the forwarded reply as to a local one. When the remote
 * does not answer in time the client gets exception 0x0B, when it cannot be reached or answers
 * garbage 0x0A, when its request queue (16, shared with actions and machines) is full 0x06. The
 * remote's own exceptions pass through unchanged. Only the `tcp` transport (plain and TLS)
 * forwards for now; other transports answer a gateway device with exception 0x0A.
 *
 * A gateway device has no points, no machines and no functions:
 * elk_device_add_point() and elk_device_add_function() fail on it, and this call fails
 * on a device that has any.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param remote Name of the remote, or NULL to make the device an ordinary one again.
 * @param unit Unit id sent to the remote; 0 = the unit of each request.
 * @return ELK_OK, or ELK_ERR_INVALID if @p dev is NULL, the remote is unknown or an MQTT
 *         publisher, or the device has points, machines or function codes. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_set_gateway(elk_t* ctx, const char* device, const char* remote, uint8_t unit);

/**
 * @brief Fills a snapshot of a device's points and faults.
 * @param ctx Context.
 * @param device Name of the device.
 * @param out Receives the snapshot.
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown device or a NULL @p out. The message is in
 *         elk_last_error().
 */
ELK_API elk_result_t	elk_device_info(elk_t* ctx, const char* device, elk_device_info_t* out);

/**
 * @brief Sets the fault of one kind on a device, replacing the fault of that kind it had (from a
 *        config or an earlier call) and restarting its schedule.
 *
 * It changes what the device does from the next request on, with the same semantics as a config
 * `(fault ...)` form (see the fault pages of the config reference). Like the HTTP control API it is
 * a host call: requests already answered are not affected.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param kind Fault kind.
 * @param fault Fault options; copied. Fields the kind does not use must be 0.
 * @return ELK_OK, or ELK_ERR_INVALID for an invalid kind, a missing required field
 *         (`delay_ms`, `code`), a field outside its range, an option of another kind, a schedule
 *         together with a percent, or a fault that a running endpoint serving the device cannot
 *         honour (`disconnect` needs a TCP-like transport, a `checksum` corruption needs a
 *         transport with a checksum). An endpoint created afterwards is not checked. The message is
 *         in elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_device_set_fault(elk_t* ctx, const char* device, elk_fault_kind_t kind,
							const elk_fault_t* fault);

/**
 * @brief Removes the fault of one kind from a device.
 * @param ctx Context.
 * @param device Name of the device.
 * @param kind Fault kind.
 * @return ELK_OK, or ELK_ERR_INVALID for an invalid device or kind, or when the kind is not
 *         set on the device.
 */
ELK_API elk_result_t	elk_device_clear_fault(elk_t* ctx, const char* device, elk_fault_kind_t kind);

/**
 * @brief Sets an endpoint fault: a fault of the endpoint's connections or line, whatever device
 *        answers (see docs/user/library/library-endpoint-faults.md).
 *
 * Only five kinds apply: ELK_FAULT_DELAY holds each reply `delay_ms` longer, ELK_FAULT_DROP never
 * writes it, ELK_FAULT_DISCONNECT closes the connection instead (tcp, rtu-tcp and ascii-tcp
 * only), ELK_FAULT_CORRUPT flips one byte of the frame on the wire and ELK_FAULT_RESTART restarts
 * the endpoint (the reply is not written, every connection and the listener, socket or line go down
 * for `delay_ms`, then it serves again at the same address; the device keeps its state; on a serial
 * line the fd is kept and input is discarded while down). An endpoint fault acts on the
 * frame the transport built, after the frame hook, and adds to the faults of the device. It
 * replaces the endpoint fault of that kind, restarts its schedule and applies from the next reply.
 * `percent` and the schedule are as in elk_fault_t; the dice use the endpoint's seed, on a stream
 * of their own.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param kind ELK_FAULT_DELAY, ELK_FAULT_DROP, ELK_FAULT_DISCONNECT, ELK_FAULT_CORRUPT or ELK_FAULT_RESTART.
 * @param fault Fault options; copied. `mode` must be ELK_CORRUPT_PDU and `code` 0; `delay_ms` is the down time.
 * @return ELK_OK, or ELK_ERR_INVALID for another kind, a disconnect on a transport without
 *         connections, a field outside its range or of another kind, or a closed endpoint. The
 *         message is in elk_last_error() of the endpoint's context.
 */
ELK_API elk_result_t	elk_endpoint_set_fault(elk_t* ctx, const char* endpoint, elk_fault_kind_t kind,
						  const elk_fault_t* fault);

/**
 * @brief Removes the endpoint fault of one kind from an endpoint.
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param kind Fault kind.
 * @return ELK_OK, or ELK_ERR_INVALID for a closed endpoint, another kind than the five of
 *         elk_endpoint_set_fault(), or when the kind is not set.
 */
ELK_API elk_result_t	elk_endpoint_clear_fault(elk_t* ctx, const char* endpoint, elk_fault_kind_t kind);

/**
 * @brief Reads one endpoint fault.
 *
 * Endpoint faults are the ones of elk_endpoint_set_fault(): delay, drop, disconnect, corrupt and
 * restart. The playground uses it to draw the faults that are set, including those a config or a
 * node set without the page.
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param kind Fault kind.
 * @param out Receives the fault as elk_endpoint_set_fault() takes it (`mode` is ELK_CORRUPT_PDU,
 *        `code` 0, and `percent` is 0 with a schedule).
 * @return true when that fault is set; false when it is not, the endpoint is closed or @p kind is
 *         not an endpoint kind.
 */
ELK_API bool		elk_endpoint_fault(elk_t* ctx, const char* endpoint, elk_fault_kind_t kind, elk_fault_t* out);


/**
 * @brief Describes a point of a device, by name.
 *
 * The layout fields are filled (`space`, `address`, `type`, `word_order`, `byte_order`, `length`,
 * `read_only`, `clock_field`, `clock_utc`) and, for a point with a time behaviour, its parameters
 * (`sine`, `lag`, `noise`, `degradation`); `value`, `ramp` and `text` are zero, and read the current
 * value with elk_device_get_value(). `kind` also takes ELK_POINT_MODEL for a static value with noise
 * or degradation, and ELK_POINT_MACHINE for a point a machine drives. The strings are borrowed
 * from the device. The points of a device are listed by elk_list() with `ELK_OBJECT_POINT`.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Name of the point.
 * @param out Receives the description.
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown device or point, or a NULL argument. The message
 *         is in elk_last_error().
 */
ELK_API elk_result_t	elk_point_info(elk_t* ctx, const char* device, const char* point, elk_point_t* out);

/**
 * @brief Adds a point to a device.
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Point description; copied.
 * @return ELK_OK, or ELK_ERR_INVALID for an invalid point: a missing, malformed or duplicate
 *         name (the name is the key of a point on its device), type does not fit the space,
 *         overlapping or out-of-range address, bad ramp, or an MQTT topic that publishes where
 *         another point does (an equivalent topic of the same device, such as "/t" and "t", or,
 *         once the device has a prefix, the same full topic as a point of another device). The
 *         message is in elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_device_add_point(elk_t* ctx, const char* device, const elk_point_t* point);

/**
 * @brief Reads consecutive raw 16-bit values of a table.
 *
 * Ramps are advanced to the current time first. Bit spaces read as 0 or 1. Host side: it never
 * calls the access hook and never runs point callbacks or actions.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param space Table.
 * @param address First address.
 * @param count Number of addresses.
 * @param out Receives @p count values.
 * @return ELK_OK, or ELK_ERR_INVALID, changing nothing, if any address is undefined or out
 *         of range. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_read(elk_t* ctx, const char* device, elk_space_t space, uint32_t address,
						   uint32_t count, uint16_t* out);
/**
 * @brief Writes consecutive raw 16-bit values, as a client write would.
 *
 * Works on every space, including the read-only ones and points configured without the
 * `writable` flag or with `read_only` (the host plays the physical side). A written ramp becomes
 * static, and matching machine on-write handlers run. Bit spaces accept only 0 or 1. It works on
 * raw register addresses (a float32 is two registers), unlike elk_device_set_value(), which
 * addresses a point. It never calls the access hook and never runs point callbacks or actions.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param space Table.
 * @param address First address.
 * @param count Number of addresses.
 * @param in @p count values to write.
 * @return ELK_OK, or ELK_ERR_INVALID, changing nothing, if any address is undefined or out
 *         of range, a value does not fit, or a point is driven by a machine or claimed with
 *         elk_device_set_value(). The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_write(elk_t* ctx, const char* device, elk_space_t space, uint32_t address,
						    uint32_t count, const uint16_t* in);

/**
 * @brief Reads the decoded value of the point called @p name, mapped or not.
 *
 * It reaches a point without a Modbus mapping, which has no table and address, as well as a
 * mapped one. Point names are unique on a device. @p out gets the type of the point (see
 * elk_value_t); for a string point set `out->text` and `out->text_size` first. Integers above
 * 2^53 are rounded to the nearest double.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param name Point name, as given to `name` of elk_point_t or `(point "NAME" ...)`.
 * @param out Receives the value.
 * @return ELK_OK, or ELK_ERR_INVALID if no point has that name or the text buffer is too small.
 *         The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_get_value(elk_t* ctx, const char* device, const char* name,
						elk_value_t* out);

/**
 * @brief Sets the value of the point called @p name from the host side, mapped or not, like a
 *        machine output.
 *
 * A numeric point becomes host-owned: a ramp stops and client writes to it get Modbus exception
 * 02 until the device restarts. Use elk_device_write() to change a value the way a client
 * would. A string point is not made host-owned: clients can still write it, and a restart
 * restores the configured text. It never calls the access hook and never runs point callbacks
 * or actions.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param name Point name.
 * @param value New value: for a bit point a bool or a number (nonzero is on), for a numeric point
 *              a number of any kind, for a string point text of at most 2 * length bytes.
 * @return ELK_OK, or ELK_ERR_INVALID if no point has that name or the value does not suit it
 *         (its type, its range, an integer above 2^53, a text too long). The message is in
 *         elk_last_error().
 */
ELK_API elk_result_t	elk_device_set_value(elk_t* ctx, const char* device, const char* name,
						const elk_value_t* value);

/** @brief Kind of Modbus client access an access hook, a point callback or a custom fault handler is asked about. */
enum elk_access_kind_t
{
	ELK_ACCESS_READ,	/**< a client is about to read a range */
	ELK_ACCESS_WRITE,	/**< a client is about to write a range */
};

/** @brief What a Modbus client access touches. */
enum elk_access_target_t
{
	ELK_TARGET_TABLE,		/**< a range of one of the four tables (the original behaviour) */
	ELK_TARGET_FILE_RECORD,	/**< one sub-request of FC 14 (read) or 15 (write) */
	ELK_TARGET_FIFO,		/**< an FC 18 FIFO queue read */
	ELK_TARGET_CANOPEN,		/**< an FC 2B/0D CANopen object read or write */
};

/**
 * @brief A Modbus client access, as seen by an access hook, a point callback (elk_point_fn) or
 *        a custom fault handler (elk_fault_fn).
 *
 * `target` says which fields are meaningful. The fields from `target` on are only set for the
 * non-table targets (zero for tables); they are appended so older code that ignores them still works.
 */
struct elk_access_t
{
	elk_access_kind_t kind;	/**< read or write */
	elk_space_t	space;		/**< TABLE: table touched */
	uint32_t	address;	/**< TABLE: first address; FILE_RECORD: first record; FIFO: pointer address; CANOPEN: first byte offset in the object */
	uint32_t	count;		/**< TABLE: registers or bits; FILE_RECORD: records; FIFO: 0; CANOPEN: bytes */
	const uint16_t*	values;		/**< TABLE and FILE_RECORD writes: the raw registers (bits as 0/1) about to be stored; reads: NULL */
	uint8_t		function_code;	/**< function code of the request (0x03, 0x10, 0x14, 0x2B, ...) */
	elk_access_target_t target;	/**< what is touched; ELK_TARGET_TABLE (0) for the four tables */
	uint16_t	file;		/**< FILE_RECORD: file number */
	uint8_t		node;		/**< CANOPEN: node id */
	uint8_t		subindex;	/**< CANOPEN: object subindex */
	uint16_t	index;		/**< CANOPEN: object index */
	const uint8_t*	data;		/**< CANOPEN writes: the bytes about to be stored; reads: NULL */
	uint32_t	data_len;	/**< CANOPEN writes: bytes in `data` (equal to `count`); reads: 0 */
};

/**
 * @brief Access hook: runs on every Modbus client read or write of a device.
 *
 * It runs on the thread that steps the endpoint and may call the other `elk_device_*` functions
 * on the same device (for example elk_device_set_value() to refresh a value before a read).
 * The pointers in the access (`values`, `data`) are valid only during the call. Code that handles
 * only tables must check `target == ELK_TARGET_TABLE`, because the other targets also reach a
 * hook that was written before they existed.
 *
 * @param user Pointer given to elk_device_set_access_hook().
 * @param ctx Context.
 * @param device Name of the device.
 * @param access The access.
 * @return 0 to let the request go on, or a Modbus exception code (1-255) to answer instead; a
 *         vetoed write changes nothing.
 */
typedef uint8_t (*elk_access_fn)(void* user, elk_t* ctx, const char* device, const elk_access_t* access);

/**
 * @brief Installs (or, with @p fn NULL, removes) the access hook of a device.
 *
 * Only Modbus client requests call it, after the range is known to be defined (reads) or
 * defined and writable (writes), never host calls (elk_device_write(), elk_device_set_value(),
 * the HTTP control API or machines). An undefined address, a read-only point or a machine-driven
 * point answers exception 02 without calling the hook. Covered (hex codes): FC 01-04 (before the table is read), 05, 06, 0F, 10,
 * 16 (the masked result) and 17 (write hook first, then the read hook once the write is applied),
 * the `registers` action of user-defined function codes, file records (FC 14 read hook once per
 * sub-request before the response is built; FC 15 write hook for every sub-request before anything is
 * written), FIFO (FC 18, before the queue is read) and CANopen objects (FC 2B/0D, before the object is read
 * or written; a veto is answered as the extended failure `CE 0x08000020`, whatever the nonzero
 * return, because the CANopen response has no place for a Modbus exception code). Not covered:
 * diagnostics and identification.
 *
 * Details per request: the hook sees the raw values about to be stored, so FC 16 reports the masked
 * result. FC 17 runs the write hook first and the read hook once the write is applied (an exception
 * from the read hook leaves the write applied). FC 14 runs the read hook once per sub-request, in
 * order, after the whole request validated, and a nonzero return skips the later sub-requests;
 * FC 15 runs the write hook for every sub-request before anything is written. FC 18 runs it after
 * the FIFO address is known to exist, so the hook can refresh the queue with elk_device_set_fifo().
 * A vetoed write changes nothing, so writes stay all-or-nothing. A returned exception counts like
 * any other (diagnostic counter, metrics). With `broadcast-execute` on, the hook runs once per
 * device. Faults still act on the response.
 *
 * A device has one hook; a new one replaces it. The hook is not part of a config and does not
 * survive elk_destroy(). It runs on the thread that steps the endpoint, so it must not block.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param fn Hook, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, ELK_ERR_INVALID if @p dev is NULL, or ELK_ERR_NOMEM.
 */
ELK_API elk_result_t	elk_device_set_access_hook(elk_t* ctx, const char* device, elk_access_fn fn, void* user);

/**
 * @brief Sets (or, with @p fn NULL, removes) the on-read callback of the point called
 *        @p point: it runs when a Modbus client reads the point, before the
 *        table value is served (see elk_point_fn).
 *
 * Only Modbus client requests call it (FC 01-04, the read half of 17 and the `registers`
 * action of a user-defined function code), never host reads (elk_device_read(),
 * elk_device_get_value(), the HTTP control API or machines), which see the stored value.
 * The callback runs next to the point's `on-read` actions from a config, in address order,
 * and may refresh the value with elk_device_set_value(); the served value is read after every
 * callback and action ran. It cannot end the request: a device-wide access hook may still
 * veto the request before the point side runs, and only a failing action answers exception 04.
 *
 * A new call replaces the callback. The callback is not part of a config and does not survive
 * elk_destroy(). It runs on the thread that steps the endpoint, so it must not block.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Name of the point.
 * @param fn Callback, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, or ELK_ERR_INVALID when the device is unknown or no point has that name.
 *         The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_point_on_read(elk_t* ctx, const char* device, const char* point,
				  elk_point_fn fn, void* user);

/**
 * @brief Sets (or, with @p fn NULL, removes) the on-write callback of the point called
 *        @p point: it runs after a Modbus client write that touches the
 *        point was applied, before the response is sent (see elk_point_fn).
 *
 * pymodbus calls `setValues` after a write; this is the same notification, so a host can react
 * to a client write (a mode change, a command register) instead of polling for it. Covered
 * (hex codes): FC 05, 06, 0F, 10, 16 (the masked result) and the write half of 17. It is not
 * called for a request answered with an exception, or for host writes (elk_device_write(),
 * elk_device_set_value(), the HTTP control API, machines). Built-in faults only alter the
 * response, so it is also called when the response is then dropped, delayed or corrupted; a
 * `restart` fault resets the device after the response is built, so the callback has already
 * run. A write that spans several points calls each point's callback once, in address order,
 * next to the point's `on-write` actions from a config. It cannot end the request: a
 * device-wide access hook may veto the write before it is applied, but the write stays applied
 * whatever the callback does.
 *
 * A new call replaces the callback. The callback is not part of a config and does not survive
 * elk_destroy(). It runs on the thread that steps the endpoint, so it must not block.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Name of the point.
 * @param fn Callback, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, or ELK_ERR_INVALID when the device is unknown or no point has that name.
 *         The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_point_on_write(elk_t* ctx, const char* device, const char* point,
				   elk_point_fn fn, void* user);

/** @brief What elk_set_ids() does with a protocol the list of ids does not name. */
enum elk_ids_merge_t
{
	ELK_IDS_REPLACE,	/**< the list is all the ids: a protocol it does not name is cleared */
	ELK_IDS_MERGE,		/**< a protocol it does not name keeps its id */
};

/**
 * @brief Sets the ids of a device or of one of its points, in any protocol.
 *
 * It is how to change an id after the device or the point exists, and the one setter for every
 * protocol: a new protocol needs no new function. Everything is checked before anything changes.
 *
 * For a device (@p point NULL) the Modbus id is its unit id (0-255) and the MQTT id the topic
 * prefix, the base of the MQTT id of its points (an MQTT broker connection of the context publishes a
 * point at `prefix` + its topic when its value changed). The prefix is at most 127 bytes and carries no
 * `+` or `#`; it has no effect unless the context has a `(remote (transport mqtt))` broker connection.
 * An empty MQTT id clears the prefix. Clearing the unit id of a device an endpoint serves, or giving it
 * one another device of a shared endpoint has, fails, and so does a prefix that would make a point
 * publish at the topic of a point of another device.
 *
 * For a point the MQTT id is its topic (at most 255 bytes, no `+` or `#`; empty clears it). Its Modbus
 * id places it in a table and cannot move: it must be the one it has, or be left out with ELK_IDS_MERGE
 * (or with ELK_IDS_REPLACE for an unmapped point). Add the point again to place it elsewhere.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param point Name of the point, or NULL for the device.
 * @param ids The ids to set, at most one per protocol; entries with ELK_PROTOCOL_NONE are skipped.
 * @param count Number of entries in @p ids.
 * @param merge ELK_IDS_REPLACE: a protocol not in @p ids is cleared. ELK_IDS_MERGE: it keeps its id.
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown device or point, an invalid list (see
 *         elk_add_device()), an invalid id or one of the conflicts above. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_set_ids(elk_t* ctx, const char* device, const char* point, const elk_id_t* ids,
				    size_t count, elk_ids_merge_t merge);

/** @brief What a custom fault acts on. */
enum elk_fault_target_kind_t
{
	ELK_FAULT_TARGET_DEVICE,	/**< the whole device; the fault's own filters choose the requests */
	ELK_FAULT_TARGET_POINT,	/**< one configured point; only requests touching it match */
	ELK_FAULT_TARGET_COUNT,
};

/** @brief Limits of a custom fault. */
enum
{
	ELK_CUSTOM_FAULT_MAX		= 4,	/**< custom faults per device */
	ELK_CUSTOM_FAULT_NAME_MAX	= 32,	/**< name buffer size, including the terminating NUL */
	ELK_CUSTOM_FAULT_MAX_FCS	= 8,	/**< function codes a custom fault can filter on */
};

/** @brief What a custom fault acts on: a tagged union, `kind` says which member is valid. */
struct elk_fault_target_t
{
	elk_fault_target_kind_t	kind;	/**< DEVICE (default) or POINT */
	/** @brief The members `kind` selects; DEVICE has none. */
	union
	{
		/** @brief ELK_FAULT_TARGET_POINT: the mapped point called `name`. */
		struct
		{
			const char*	name;		/**< name of the point; a handler gets the library's string */
		} point;
	};
};

/**
 * @brief Custom fault handler: runs before a matching request is processed.
 *
 * It runs on the thread that steps the endpoint, with the context lock held, and is called for
 * EVERY request that matches the fault, whether the trigger fired or not, so a handler can undo
 * what it did when the fault stops firing. It may call the other `elk_device_*` functions on
 * the device (they take the host path, so no hook, point callback, action or machine handler runs
 * and a write behaves like a
 * host write), so what it changes is what the request then reads. It must not block or step or
 * close the endpoint. elk_device_set_custom_fault() and elk_device_clear_custom_fault()
 * fail with ELK_ERR_INVALID when called from a handler. The request is always served normally
 * afterwards; a failing handler is only logged (at the debug level, when `fired`).
 *
 * @param user Pointer given in elk_custom_fault_t::user, passed back untouched.
 * @param ctx Context.
 * @param device Name of the device.
 * @param target What the fault acts on.
 * @param access The request that matched: `kind` read (FC 01-04, 23) or write (FC 05, 06, 15, 16,
 *        22), `space`, `address`, `count` and `function_code`, with `target` ELK_TARGET_TABLE.
 *        FC 23 reports its read range. `values` and `data` are NULL (the request is not
 *        processed yet). Requests without a table range (diagnostics, identification, file
 *        records, FIFO, CANopen, user function codes) have `count` 0.
 * @param fired Whether the trigger fired for this request.
 * @return ELK_OK, or any other result when the handler failed.
 */
typedef elk_result_t (*elk_fault_fn)(void* user, elk_t* ctx, const char* device,
					   const elk_fault_target_t* target,
					   const elk_access_t* access, bool fired);

/**
 * @brief A user-defined fault: a named trigger, request filters, a target and a handler.
 *
 * A zeroed struct is the default: set `name` and `fn` and change what you need.
 * Exactly one trigger: `percent` (0 = 100), a schedule (`schedule_count` not 0, then
 * `percent` must stay 0 or 100) or `every` (not 0, then `percent` must stay 0 or 100). With `every` N and
 * `fire` K, the first K of each N consecutive matching requests fire. A request matches when it
 * passes the function code filter and, for a DEVICE target, the address filter, or, for a POINT
 * target, when it reads or writes the point's table and addresses. Requests that do not match
 * never fire, advance a counter or schedule, or call the handler. Broadcasts, devices in
 * listen-only mode and gateway devices never decide a custom fault.
 */
struct elk_custom_fault_t
{
	char			name[ELK_CUSTOM_FAULT_NAME_MAX];	/**< unique per device; 1 to 31 of letters, digits, `_` and `-` */
	uint32_t		percent;	/**< chance per matching request, 1 to 100; 0 = 100 (0 or 100 with `every` or a schedule) */
	uint32_t		every;		/**< 0 (off) or 2 to 65535 */
	uint32_t		fire;		/**< with `every`: 1 to every-1, how many of each `every` requests fire; 0 = 1 */
	uint32_t		schedule_count;	/**< 0 (no schedule) to ELK_FAULT_MAX_STEPS */
	/** @brief One step of the schedule, as in elk_fault_t. */
	struct
	{
		uint32_t	after_ms;	/**< wait before the step, 0 to 86400000 */
		uint32_t	count;		/**< consecutive requests the step affects, 1 to 1000000 */
	} schedule[ELK_FAULT_MAX_STEPS];
	uint32_t		fc_count;	/**< function codes in `fcs`; 0 matches every function code */
	uint8_t			fcs[ELK_CUSTOM_FAULT_MAX_FCS];	/**< function codes, 1 to 127 */
	bool			address_filter;	/**< DEVICE target only: requests whose address range overlaps address_first..address_last match */
	uint16_t		address_first;	/**< first address of the filter */
	uint16_t		address_last;	/**< last address of the filter, not below address_first */
	elk_fault_target_t	target;		/**< what the fault acts on; DEVICE by default */
	elk_fault_fn		fn;		/**< the handler; required */
	void*			user;		/**< passed back to `fn`; may be NULL */
};

/**
 * @brief Sets a custom fault on a device: replaces the one of the same name (its trigger progress
 *        restarts) or adds it.
 *
 * The fault applies from the next request. Like elk_device_set_fault() it is a host call. A
 * device has at most ELK_CUSTOM_FAULT_MAX. The fault does not survive elk_destroy().
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param fault Custom fault; copied.
 * @return ELK_OK, ELK_ERR_INVALID for a NULL argument, an invalid fault (name, trigger,
 *         range, filter, target or a missing handler), a POINT target that is not the name of a mapped point,
 *         a full table (a new name when the device already has
 *         ELK_CUSTOM_FAULT_MAX), or a call from inside a custom fault handler, or
 *         ELK_ERR_NOMEM. The message is in elk_last_error() of the device's context.
 */
ELK_API elk_result_t	elk_device_set_custom_fault(elk_t* ctx, const char* device,
							       const elk_custom_fault_t* fault);

/**
 * @brief Removes the custom fault of that name from a device.
 * @param ctx Context.
 * @param device Name of the device.
 * @param name Name given to elk_device_set_custom_fault().
 * @return ELK_OK, or ELK_ERR_INVALID for an invalid device or NULL name, when the device
 *         has no custom fault of that name, or for a call from inside a custom fault handler.
 */
ELK_API elk_result_t	elk_device_clear_custom_fault(elk_t* ctx, const char* device, const char* name);

/**
 * @brief Reads one custom fault of a device, by name.
 *
 * The custom faults of a device are listed by elk_list() with `ELK_OBJECT_CUSTOM_FAULT`.
 * @param ctx Context.
 * @param device Name of the device.
 * @param name Name of the custom fault.
 * @param out Receives the fault as it was set, `fn` and `user` included (`fn` is NULL for a
 *        fault that did not come from elk_device_set_custom_fault()).
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown device or fault, or a NULL argument (@p out is
 *         untouched). The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_custom_fault_info(elk_t* ctx, const char* device, const char* name,
					      elk_custom_fault_t* out);

/**
 * @brief Post-write hook: runs after a Modbus client write was applied.
 *
 * It runs on the thread that steps the endpoint and may call the other `elk_device_*` functions
 * on the same device (they take the host path, so they never call the hooks again). The pointers
 * in the access are valid only during the call.
 *
 * @param user Pointer given to elk_device_set_written_hook().
 * @param ctx Context.
 * @param device Name of the device.
 * @param access The write: `kind` is ELK_ACCESS_WRITE, `values` the registers (bits as 0/1) that
 *        were stored (the masked result for FC 16), `function_code`, `target` and the range as for
 *        the access hook (ELK_TARGET_TABLE or ELK_TARGET_FILE_RECORD).
 */
typedef void (*elk_written_fn)(void* user, elk_t* ctx, const char* device, const elk_access_t* access);

/**
 * @brief Installs (or, with @p fn NULL, removes) the post-write hook of a device.
 *
 * pymodbus calls `setValues` after a write; this is the same notification, so a host can react to
 * a client write (a mode change, a command register) instead of polling for it. It is called once
 * per written range, after the write is applied, for FC 05, 06, 0F, 10, 16 (the masked result), 17
 * (the write half, before the read half is answered) and, once per sub-request, for FC 15 file
 * records (ELK_TARGET_FILE_RECORD). With `broadcast-execute` on it runs once per device.
 *
 * It is not called for a write the access hook vetoed, for a request answered with an exception,
 * or for host writes (elk_device_write(), elk_device_set_value(), the HTTP control API,
 * machines). Built-in faults only alter the response, so it is also called when the response is
 * then dropped, delayed or corrupted; a `restart` fault resets the device after the response is
 * built, so the hook has already run. FC 15 sub-requests are applied in order and the hook of an
 * earlier one runs before the later ones are written.
 *
 * A device has one hook; a new one replaces it. The hook is not part of a config and does not
 * survive elk_destroy(). It must not block.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param fn Hook, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, ELK_ERR_INVALID if @p dev is NULL, or ELK_ERR_NOMEM.
 */
ELK_API elk_result_t	elk_device_set_written_hook(elk_t* ctx, const char* device, elk_written_fn fn, void* user);

/**
 * @name Functions
 * @{
 */

/** @brief Largest reply data of a elk_function_fn: the 253-byte PDU less the function code. */
enum { ELK_FUNCTION_REPLY_MAX = 252 };

/** @brief The protocol a elk_call_t came in on; it tags `elk_call_t.payload`. */
enum elk_call_kind_t
{
	ELK_CALL_MODBUS,	/**< a request with a user-defined function code, `payload.modbus` */
};

/** @brief What a elk_function_fn answers with. */
enum elk_reply_kind_t
{
	ELK_REPLY_DATA,		/**< reply with `data[0..len)`; the default, an empty reply when untouched */
	ELK_REPLY_EXCEPTION,	/**< Modbus exception `code` (1-255) */
	ELK_REPLY_NONE,		/**< no response (the request still counts and is logged) */
};

/**
 * @brief One call of a function: which protocol it came in on and what the client sent.
 *
 * `kind` tags `payload`; read only the member it names.
 */
struct elk_call_t
{
	elk_call_kind_t	kind;		/**< protocol of the call */
	const char*	function;	/**< name of the called function, valid during the call */
	/** @brief The call's data, one member per protocol. */
	union
	{
		/** @brief ELK_CALL_MODBUS: a request. */
		struct
		{
			uint8_t		unit_id;	/**< unit id of the request (the device's own, or the one an
							     any-unit device received; 0 for a broadcast executed on every
							     device) */
			uint8_t		function_code;	/**< the function code, 1-127 */
			const uint8_t*	data;		/**< request data: the bytes after the function code */
			size_t		len;		/**< bytes in `data` */
		} modbus;
	} payload;				/**< the call's data, tagged by `kind` */
};

/**
 * @brief What a elk_function_fn writes: the response and its data.
 *
 * It is zero-initialised when the callback is entered: `kind` ELK_REPLY_DATA, `len` 0, which
 * answers with no data. `data` and `cap` are set by the library.
 */
struct elk_reply_t
{
	elk_reply_kind_t kind;		/**< the response; ELK_REPLY_DATA by default */
	uint8_t		code;		/**< ELK_REPLY_EXCEPTION: the Modbus exception code, 1-255 */
	uint8_t*	data;		/**< buffer for the reply data, the bytes after the function code */
	size_t		cap;		/**< size of `data`, ELK_FUNCTION_REPLY_MAX */
	size_t		len;		/**< ELK_REPLY_DATA: bytes written to `data`; above `cap` it is
					     answered as exception 04 (slave device failure) */
};

/**
 * @brief Callback that answers a function (see elk_device_add_function()).
 *
 * One callback serves every protocol of the function and tells them apart by `call->kind`. It runs
 * on the thread that steps the endpoint and may call the other `elk_device_*` functions on the same
 * device; it must not block. `call` and `reply->data` are valid only during the call. A
 * ELK_REPLY_EXCEPTION with `code` 0 is answered as exception 04 (slave device failure).
 *
 * @param user Pointer given to elk_device_add_function().
 * @param ctx Context.
 * @param device Name of the device.
 * @param call What the client sent.
 * @param reply What to answer.
 */
typedef void (*elk_function_fn)(void* user, elk_t* ctx, const char* device, const elk_call_t* call,
				   elk_reply_t* reply);

/** @brief One function of an elk_device_options_t, as elk_device_add_function(). */
struct elk_function_t
{
	const char*		name;	/**< 1 to 63 lowercase letters, digits or '-', unique on the device; copied */
	elk_function_ids_t	id;	/**< address in each protocol; at least one member must be set */
	elk_function_fn		fn;	/**< callback that answers it; required */
	void*			user;	/**< pointer passed back to `fn` */
};

/**
 * @brief Adds a function answered by a callback.
 *
 * Works like `(function "NAME" (id (modbus CODE)) ...)` in a config, with the callback in place of
 * the `(on ...)` cases: the request goes through the same unit routing, faults, listen-only, FC 08
 * counters, metrics, access log and (with `broadcast-execute`) broadcast handling, where the
 * callback runs once per device and its reply is dropped. A callback's reply is limited to
 * ELK_FUNCTION_REPLY_MAX bytes. A device has at most 8 functions, config ones included. It is
 * listed by elk_device_info(), is not part of a config, cannot be removed and does not survive
 * elk_destroy().
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param function The function; copied, `fn` must not be NULL.
 * @return ELK_OK, ELK_ERR_INVALID if @p dev or @p function is NULL, the name is invalid or used,
 *         `fn` is NULL, no id member is set, the Modbus code is out of range, built in or already
 *         used by the device (by config or by this function), the device is a gateway or already
 *         has 8 functions, or ELK_ERR_NOMEM. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_add_function(elk_t* ctx, const char* device, const elk_function_t* function);

/** @} */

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
ELK_API elk_result_t	elk_device_add_file_record(elk_t* ctx, const char* device, uint16_t file, uint16_t record,
							      uint16_t count, const uint16_t* values);

/**
 * @brief Reads @p count consecutive file records starting at @p record (host side, no hook).
 * @param ctx Context.
 * @param device Name of the device.
 * @param file File number.
 * @param record First record number.
 * @param count Number of records.
 * @param out Receives @p count values.
 * @return ELK_OK, or ELK_ERR_INVALID if the file or any record is not defined, @p count is 0
 *         or @p out is NULL. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_read_file_records(elk_t* ctx, const char* device, uint16_t file, uint16_t record,
								uint16_t count, uint16_t* out);

/**
 * @brief Writes @p count consecutive file records starting at @p record (host side, no hook).
 * @param ctx Context.
 * @param device Name of the device.
 * @param file File number.
 * @param record First record number.
 * @param count Number of records.
 * @param values @p count values to store.
 * @return ELK_OK, or ELK_ERR_INVALID if the file or any record is not defined, @p count is 0
 *         or @p values is NULL; nothing is written then. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_write_file_records(elk_t* ctx, const char* device, uint16_t file, uint16_t record,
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
ELK_API elk_result_t	elk_device_add_fifo(elk_t* ctx, const char* device, uint16_t address, uint16_t count,
						       const uint16_t* values);

/**
 * @brief Replaces the contents of the FIFO queue at @p address (host side, no hook).
 *
 * Typically called from an access hook to refresh the queue just before a client reads it.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param address FIFO pointer address of an existing queue.
 * @param count New number of values, 0-31.
 * @param values @p count values; copied; may be NULL when @p count is 0.
 * @return ELK_OK, or ELK_ERR_INVALID if no queue is defined at @p address or @p count is
 *         above 31. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_set_fifo(elk_t* ctx, const char* device, uint16_t address, uint16_t count,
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
ELK_API elk_result_t	elk_device_add_canopen_object(elk_t* ctx, const char* device, uint8_t node, uint16_t index,
								 uint8_t subindex, uint16_t length, const uint8_t* data);

/**
 * @brief Reads @p count bytes at @p offset of a CANopen object (host side, no hook).
 * @param ctx Context.
 * @param device Name of the device.
 * @param node Node id.
 * @param index Object index.
 * @param subindex Object subindex.
 * @param offset First byte.
 * @param count Number of bytes.
 * @param out Receives @p count bytes.
 * @return ELK_OK, or ELK_ERR_INVALID if the object does not exist or the range is outside
 *         its length. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_read_canopen(elk_t* ctx, const char* device, uint8_t node, uint16_t index,
							   uint8_t subindex, uint16_t offset, uint16_t count,
							   uint8_t* out);

/**
 * @brief Writes @p count bytes at @p offset of a CANopen object (host side, no hook).
 *
 * The object keeps its length, as for a client write.
 *
 * @param ctx Context.
 * @param device Name of the device.
 * @param node Node id.
 * @param index Object index.
 * @param subindex Object subindex.
 * @param offset First byte.
 * @param count Number of bytes.
 * @param data @p count bytes to store.
 * @return ELK_OK, or ELK_ERR_INVALID if the object does not exist or the range is outside
 *         its length. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_device_write_canopen(elk_t* ctx, const char* device, uint8_t node, uint16_t index,
							    uint8_t subindex, uint16_t offset, uint16_t count,
							    const uint8_t* data);

/* ---- Endpoint ---- */

/** @brief Transport of an endpoint, a client or a remote. New transports are appended, so values stay stable. */
enum elk_transport_t
{
	ELK_TRANSPORT_TCP,		/**< Modbus TCP (MBAP), optionally TLS */
	ELK_TRANSPORT_RTU_PTY,		/**< RTU on a new PTY; see elk_endpoint_pty_name() */
	ELK_TRANSPORT_RTU_DEVICE,		/**< RTU on the serial device `path` */
	ELK_TRANSPORT_RTU_TCP,		/**< RTU frames over TCP */
	ELK_TRANSPORT_ASCII_PTY,		/**< ASCII on a new PTY; see elk_endpoint_pty_name() */
	ELK_TRANSPORT_ASCII_DEVICE,	/**< ASCII on the serial device `path` */
	ELK_TRANSPORT_ASCII_TCP,		/**< ASCII frames over TCP */
	ELK_TRANSPORT_RTU_FD,		/**< RTU on an open byte-stream fd you own */
	ELK_TRANSPORT_ASCII_FD,		/**< ASCII on an open byte-stream fd you own */
	ELK_TRANSPORT_UDP,		/**< Modbus UDP: one MBAP ADU per datagram */
	ELK_TRANSPORT_ASCII_UDP,		/**< Modbus ASCII: one CRLF-terminated frame per datagram */
	ELK_TRANSPORT_RTU_UDP,		/**< RTU frames, one per UDP datagram */
	ELK_TRANSPORT_MQTT,		/**< MQTT 3.1.1 to a broker: a remote transport (a `(remote ... (transport mqtt))` or elk_context_add_remote() publishes to it) and a client transport (elk_client_open(), see elk_client_read()); never an endpoint transport */
};

/**
 * @brief Name of a transport, as the config's `(transport NAME)` spells it, e.g. "rtu-tcp".
 *
 * Endpoints, clients and remotes share the transports and their names; a client or remote takes the
 * network transports and ELK_TRANSPORT_RTU_DEVICE / ELK_TRANSPORT_ASCII_DEVICE for a serial line.
 * @param transport Any value.
 * @return The name, or "" for a value out of range.
 */
ELK_API const char*	elk_transport_name(elk_transport_t transport);

/** @brief Serial line parity; mark and space need CMSPAR support. */
enum elk_parity_t
{
	ELK_PARITY_NONE,
	ELK_PARITY_EVEN,
	ELK_PARITY_ODD,
	ELK_PARITY_MARK,
	ELK_PARITY_SPACE,
};

/**
 * @brief How a serial line is switched between receiving and transmitting on an RS-485 bus.
 *
 * Most USB adapters switch by themselves and need ELK_RS485_OFF.
 */
enum elk_rs485_t
{
	ELK_RS485_OFF,	/**< nothing: the adapter or the wiring handles the direction */
	ELK_RS485_KERNEL,	/**< the serial driver toggles RTS around each transmission (Linux TIOCSRS485, Windows RTS toggle); fails if the driver has no RS-485 support */
	ELK_RS485_RTS,	/**< elk toggles RTS itself (or calls `set_rts`): assert, wait the delay before, send, wait until the last bit has left the UART, wait the delay after, release; works with any driver that has the RTS modem line */
};

/**
 * @brief Switches the transmit-enable line of an RS-485 adapter (ELK_RS485_RTS with a callback).
 *
 * It replaces the RTS modem line: elk calls it at open with false and around every
 * transmission. It runs inside the endpoint or client step with the context lock held, so it must
 * return quickly and must not call elk functions on that context.
 * @param user Pointer given as `set_rts_user`.
 * @param transmit true to enable the transmitter, false to receive. This is the logical state:
 *        `rts_active_low` is not applied to it.
 */
typedef void (*elk_rts_fn)(void* user, bool transmit);

/** @brief RS-485 direction control of a serial line: the `rs485` member of the endpoint and client options. */
struct elk_rs485_options_t
{
	elk_rs485_t	mode;			/**< ELK_RS485_OFF (zero) leaves the other fields unused */
	bool		rts_active_low;		/**< false asserts RTS while sending (the usual wiring), true asserts it while receiving; Windows supports only false */
	uint32_t	rts_delay_before_us;	/**< 0 to 100000, RTS to the first bit; ELK_RS485_KERNEL: the driver takes whole milliseconds, so it rounds up, and Windows supports only 0; ELK_RS485_RTS: exact */
	uint32_t	rts_delay_after_us;	/**< 0 to 100000, last bit to RTS release; like the delay before */
	elk_rts_fn	set_rts;		/**< ELK_RS485_RTS only (ELK_ERR_INVALID otherwise): called instead of driving the RTS line; NULL drives it */
	void*		set_rts_user;		/**< first argument of `set_rts` */
};

/** @brief Minimum TLS version of a TLS endpoint. */
enum elk_tls_version_t
{
	ELK_TLS_1_2,
	ELK_TLS_1_3,
};

/**
 * @brief Endpoint settings. A zeroed struct is the default: TCP on 127.0.0.1:1502, serial lines 8N1,
 *        TLS clients verified. Fields a transport does not use are ignored.
 *
 * Fields by transport: TCP uses address, port, idle_timeout_ms and the tls_* fields; RTU_TCP and
 * ASCII_TCP use address, port and idle_timeout_ms (RTU_TCP also baud, frame_gap_ms,
 * broadcast_execute); UDP, RTU_UDP and ASCII_UDP use address and port (RTU_UDP also
 * broadcast_execute); the PTY and DEVICE transports use the serial line fields and RTU timing (`path`
 * for DEVICE); the FD transports use `fd`, a byte stream you already own (a socketpair or PTY master),
 * never closed by the library. All transports use `seed`. The HTTP fields are independent of the transport.
 * An endpoint serves the devices that list its `id` (elk_device_add_endpoint()); a device that
 * lists no endpoint is served by none, and a config without an (endpoint ...) form has no
 * endpoints at all. The devices are picked when the endpoint is created. A context holds up to
 * ELK_MAX_ENDPOINTS endpoints, which elk_step() and elk_run() drive together.
 *
 * The live terminal UI is a setting of the context, independent of endpoints: see
 * elk_set_tui(). Read values go to stdout, not through elk_set_log_sink().
 */
struct elk_endpoint_options_t
{
	elk_transport_t	transport;			/**< transport */
	const char*	address;		/**< TCP-family and UDP transports: an IP address or a host name (resolved at creation, IPv4 first); NULL = 127.0.0.1; "0.0.0.0" opts in to remote access */
	uint16_t	port;			/**< TCP-family and UDP transports; 0 = 1502 (802 is the convention with TLS); ignored with `any_port` */
	bool		any_port;		/**< TCP-family and UDP transports: the OS picks a free port (read it back with elk_endpoint_options()) */
	const char*	path;			/**< *_DEVICE transports */
	int		fd;			/**< *_FD transports only: yours, never closed by the library (0 is stdin, a valid descriptor) */
	uint32_t	seed;			/**< fault dice seed; 0 = fixed default */
	uint32_t	idle_timeout_ms;	/**< TCP-family transports; 0 = never */
	uint32_t	frame_gap_ms;		/**< RTU transports: inter-frame gap override; 0 = auto */
	uint32_t	baud;			/**< RTU timing and serial speed; 0 = unknown */
	bool		strict_t15;		/**< RTU byte streams: discard frames with a t1.5 gap */
	bool		broadcast_execute;	/**< RTU modes: run unit-0 requests (still no reply) */
	uint32_t	data_bits;		/**< serial: 0 = 8, or 7 or 8 (RTU always uses 8) */
	elk_parity_t	parity;			/**< serial */
	uint32_t	stop_bits;		/**< serial: 0 = 1, or 1 or 2 */
	bool		tls_enabled;		/**< ELK_TRANSPORT_TCP only; needs a build with TLS (creation fails otherwise) */
	uint32_t	tls_handshake_timeout_ms;	/**< close unfinished handshakes after this; 0 = 10000 */
	const char*	tls_certificate;	/**< server certificate chain, PEM file */
	const char*	tls_private_key;	/**< server private key, PEM file */
	const char*	tls_ca_certificate;	/**< needed unless `tls_optional_client_certificate`: clients are verified against it */
	bool		tls_optional_client_certificate;	/**< accept clients without a certificate (default: reject them) */
	elk_tls_version_t tls_min_version;	/**< minimum TLS version */
	const char*	tls_ciphers_1_2;	/**< NULL = OpenSSL default */
	const char*	tls_ciphersuites_1_3;	/**< NULL = OpenSSL default */
	const char*	http_address;		/**< HTTP /healthz, /readyz, /metrics endpoint: an IP address or a host name; NULL = off */
	uint16_t	http_port;		/**< endpoint port, used when http_address is set; 0 = 9102; ignored with `http_any_port` */
	bool		http_any_port;		/**< the OS picks a free HTTP port (read it back with elk_endpoint_options()) */
	bool		http_control;		/**< serve the runtime control API under /api/ (needs the endpoint; no authentication) */
	bool		http_ui;		/**< serve the web UI on `/` (needs the endpoint; implies http_control) */
	const char*	http_allowed_hosts;	/**< extra Host names /api/ and the UI accept (loopback and the endpoint address always passes): up to 8 comma-separated names; NULL = none */
	const char*	id;			/**< names the endpoint: required, unique among the live endpoints of the context, at most 31 bytes; prefixes its log lines */
	bool		char_timing;		/**< RTU byte streams: date every character (t1.5 and t3.5 between them) and, off a real serial port, send replies at the line rate; needs `baud` (a device may take it from the tty); supersedes `strict_t15` */
	elk_rs485_options_t rs485;		/**< DEVICE modes only (other modes reject anything but `mode` ELK_RS485_OFF): RS-485 direction control */
	const elk_fault_t* const* faults;	/**< endpoint faults indexed by elk_fault_kind_t
						     (delay, drop, disconnect, corrupt and restart),
						     applied once the endpoint runs; a NULL entry
						     means no fault of that kind, NULL itself none */
};

/** @brief The standard objects of Read Device Identification (FC 43 / 14). */
enum elk_id_object_kind_t
{
	ELK_ID_VENDOR_NAME,		/**< default "elk" */
	ELK_ID_PRODUCT_CODE,		/**< default "elk" */
	ELK_ID_MAJOR_MINOR_REVISION,	/**< default "1.0" */
	ELK_ID_VENDOR_URL,		/**< default "" */
	ELK_ID_PRODUCT_NAME,		/**< default "" */
	ELK_ID_MODEL_NAME,		/**< default "" */
	ELK_ID_USER_APPLICATION_NAME,	/**< default "" */
};

/** @brief One identification object of an elk_device_options_t. */
struct elk_id_object_t
{
	uint8_t		id;	/**< an elk_id_object_kind_t, or 128-255 for an extended object */
	const char*	value;	/**< text, at most 244 bytes, copied; not empty for an extended object */
};

/** @brief Consecutive file records of an elk_device_options_t, as elk_device_add_file_record(). */
struct elk_file_record_t
{
	uint16_t	file;		/**< file number, 1-65535 */
	uint16_t	record;		/**< first record number */
	uint16_t	count;		/**< number of records, 1-126 */
	const uint16_t*	values;		/**< `count` initial values, copied */
};

/** @brief A FIFO queue of an elk_device_options_t, as elk_device_add_fifo(). */
struct elk_fifo_t
{
	uint16_t	address;	/**< FIFO pointer address */
	uint16_t	count;		/**< initial number of values, 0-31 */
	const uint16_t*	values;		/**< `count` values, copied; may be NULL when `count` is 0 */
};

/** @brief A CANopen object of an elk_device_options_t, as elk_device_add_canopen_object(). */
struct elk_canopen_object_t
{
	uint8_t		node;		/**< node id, 1-127 */
	uint8_t		subindex;	/**< object subindex */
	uint16_t	index;		/**< object index */
	uint16_t	length;		/**< object size in bytes, 1-238 */
	const uint8_t*	data;		/**< `length` initial bytes, copied */
};

/**
 * @brief One device of an elk_options_t: its ids, points, endpoint bindings and faults.
 *
 * A zero-initialised device has no name, which elk_build() refuses: set `name`. It has no ids, points, endpoints or faults. The arrays
 * are read during elk_build() and not kept.
 */
struct elk_device_options_t
{
	const char*		name;		/**< name, copied; required */
	elk_id_t		ids[ELK_PROTOCOL_COUNT];	/**< Modbus unit id and MQTT prefix, as for elk_add_device() */
	const elk_point_t*	points;		/**< points, copied in order */
	uint32_t		point_count;	/**< number of entries in `points` */
	const char* const*	endpoints;	/**< ids of the endpoints that serve the device; copied */
	uint32_t		endpoint_count;	/**< number of entries in `endpoints` */
	const elk_fault_t* const* faults;	/**< indexed by elk_fault_kind_t; a NULL entry means no
						     fault of that kind, NULL itself none */
	bool			any_unit;	/**< also answer every unit id no other device has */
	const char*		gateway;	/**< name of the remote the device forwards every request to,
						     as elk_device_set_gateway(); NULL for an ordinary device;
						     a gateway device has no points */
	uint8_t			gateway_unit;	/**< unit id sent to that remote; 0 = the unit of each
						     request */
	const elk_function_t*		functions;	/**< functions, copied in order; together with
						     the config ones, at most 8 per device */
	uint32_t			function_count;	/**< number of entries in `functions` */
	const elk_custom_fault_t*	custom_faults;	/**< custom faults, copied in order; at most
						     ELK_CUSTOM_FAULT_MAX per device */
	uint32_t			custom_fault_count;	/**< number of entries in `custom_faults` */
	const elk_file_record_t*	file_records;	/**< file records (FC 20 and 21), copied */
	uint32_t			file_record_count;	/**< number of entries in `file_records` */
	const elk_fifo_t*		fifos;		/**< FIFO queues (FC 24), copied */
	uint32_t			fifo_count;	/**< number of entries in `fifos` */
	const elk_canopen_object_t*	canopen_objects;	/**< CANopen objects (FC 43 / 13), copied */
	uint32_t			canopen_object_count;	/**< number of entries in `canopen_objects` */
	const elk_id_object_t*		device_id_objects;	/**< identification objects (FC 43 / 14), each id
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
 * @brief The options of a whole context for elk_build().
 *
 * The arrays are read during the build and not kept. Devices are created first, then their
 * points, endpoint bindings and the remotes, the gateways, the endpoints (with their faults) and
 * the device faults. Options with no endpoints build a device-only context, as a config without
 * `(endpoint ...)` does.
 *
 * An endpoint entry is an elk_endpoint_options_t used as it is, faults included: they are set
 * once the endpoint is created, as elk_endpoint_create() does.
 */
struct elk_options_t
{
	const elk_device_options_t*	devices;	/**< devices, built in order */
	uint32_t			device_count;	/**< number of entries in `devices` */
	const elk_endpoint_options_t*	endpoints;	/**< endpoint options, built in order */
	uint32_t			endpoint_count;	/**< number of entries in `endpoints` */
	const elk_remote_options_t*	remotes;		/**< remotes, built in order */
	uint32_t			remote_count;	/**< number of entries in `remotes` */
	uint32_t			tui_ms;		/**< terminal UI interval, 0 = off, otherwise 10 to 60000 */
};

/**
 * @brief Starts an endpoint for the devices that list its id.
 *
 * The endpoint serves only the devices assigned to it (elk_device_add_endpoint() or the
 * config's `(endpoints ...)`); devices added or assigned later are not served by this endpoint.
 * A device that lists no endpoint is served by no endpoint.
 *
 * @param ctx Context with at least one device for this endpoint.
 * @param options Endpoint settings; strings are copied, and the faults it lists are set before
 *        it returns, as elk_endpoint_set_fault() would.
 * @return ELK_OK, or the reason the options are invalid or the transport cannot start (port in
 *         use, serial device missing, TLS files unreadable, no devices, ELK_MAX_ENDPOINTS
 *         reached): ELK_ERR_INVALID, ELK_ERR_SERIAL, ELK_ERR_LISTEN or ELK_ERR_NOMEM.
 *         The message is in elk_last_error(); a fault that does not apply closes the endpoint
 *         and names it, `faults[error]`.
 */
ELK_API elk_result_t	elk_endpoint_create(elk_t* ctx, const elk_endpoint_options_t* options);

/**
 * @brief Builds a whole context in one call from a description.
 *
 * The declarative path: devices, their points and faults, their endpoint bindings, the endpoints
 * and their faults are described as data and built together. The context is created by this call and
 * returned through @p out; it is destroyed with elk_destroy() like one from elk_create(). A
 * failure destroys the half-built context, leaves @p out NULL and puts the reason in
 * elk_last_error(NULL), naming the entry that failed as the options do, by name when it has one
 * (`devices[boiler].points[temperature]: ...`, `endpoints[plc]: ...`) and by index otherwise
 * (`devices[0].point_count is not 0 but points is NULL`).
 *
 * Links are not fields yet. Machines and point actions are config forms only; a program gets the
 * same effects with point callbacks and device hooks.
 *
 * @param out Receives the context, or NULL on failure.
 * @param options Options; the arrays are read during the call and not kept.
 * @return ELK_OK, ELK_ERR_INVALID for a NULL argument or an invalid options entry, or the
 *         reason a device or endpoint cannot be created (ELK_ERR_NOMEM, ELK_ERR_UNSUPPORTED, ELK_ERR_LISTEN,
 *         ELK_ERR_SERIAL). The message is in elk_last_error(NULL) on failure.
 */
ELK_API elk_result_t	elk_build(elk_t** out, const elk_options_t* options);

/**
 * @brief Starts an endpoint with the (endpoint ...) section of the last elk_load_config().
 * @param ctx Context with a loaded config.
 * @return ELK_OK, ELK_ERR_INVALID if no config is loaded, ELK_ERR_UNSUPPORTED without
 *         config support, or see elk_endpoint_create(). The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_endpoint_create_from_config(elk_t* ctx);

/**
 * @brief Returns how many (endpoint ...) sections the last elk_load_config() read.
 * @param ctx Context.
 * @return The count (a config without any (endpoint ...) section yields 0: its devices are only
 *         simulated), or 0 if no config is loaded or the build has no config support.
 */
ELK_API size_t	elk_config_endpoint_count(const elk_t* ctx);

/**
 * @brief Starts the endpoint number @p index of the last elk_load_config(), serving the devices
 *        assigned to it.
 *
 * Index 0 is elk_endpoint_create_from_config().
 * @param ctx Context with a loaded config.
 * @param index Position of the (endpoint ...) section, below elk_config_endpoint_count().
 * @return ELK_OK, or see elk_endpoint_create_from_config(); an index out of range fails with
 *         ELK_ERR_INVALID.
 */
ELK_API elk_result_t	elk_endpoint_create_from_config_at(elk_t* ctx, size_t index);

/**
 * @brief Returns the (endpoint ...) section of the last elk_load_config() as options.
 * @param ctx Context.
 * @param out Receives the options; strings are borrowed from the context.
 * @return ELK_OK, ELK_ERR_INVALID if no config is loaded, or ELK_ERR_UNSUPPORTED without
 *         config support. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_config_endpoint_options(elk_t* ctx, elk_endpoint_options_t* out);

/**
 * @brief Returns the endpoint section number @p index of the last elk_load_config() as options.
 * @param ctx Context.
 * @param index Position of the section, below elk_config_endpoint_count(); 0 is
 *        elk_config_endpoint_options().
 * @param out Receives the options; strings are borrowed from the context.
 * @return ELK_OK, ELK_ERR_INVALID if no config is loaded or @p index is out of range, or
 *         ELK_ERR_UNSUPPORTED without config support. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_config_endpoint_options_at(elk_t* ctx, size_t index,
								elk_endpoint_options_t* out);

/**
 * @brief Reads one endpoint fault of the endpoint section number @p index of the loaded config.
 *
 * Endpoint faults are the `(fault ...)` forms of a `(endpoint ...)`; elk_endpoint_create_from_config_at()
 * sets them on the endpoint it creates.
 * @param ctx Context.
 * @param index Position of the section, below elk_config_endpoint_count().
 * @param kind ELK_FAULT_DELAY, ELK_FAULT_DROP, ELK_FAULT_DISCONNECT, ELK_FAULT_CORRUPT or ELK_FAULT_RESTART.
 * @param out Receives the fault (percent, delay_ms or schedule), as elk_endpoint_set_fault() takes it.
 * @return true if that section has an endpoint fault of that kind; false when it has none, no config is
 *         loaded, @p index is out of range or the build has no config support.
 */
ELK_API bool	elk_config_endpoint_fault(elk_t* ctx, size_t index, elk_fault_kind_t kind,
					elk_fault_t* out);

/**
 * @brief Validates options exactly as elk_endpoint_create() would, without starting anything.
 *
 * Checks the device path, fd, serial line, string lengths, TLS files (through a throwaway TLS
 * context) and the endpoint faults of `options->faults`, but opens no listener, serial device or
 * PTY, so a port in use still passes.
 *
 * @param ctx Context.
 * @param options Endpoint settings.
 * @return ELK_OK if elk_endpoint_create() would accept the options, else ELK_ERR_INVALID
 *         or ELK_ERR_LISTEN (TLS setup); the message is in elk_last_error().
 */
ELK_API elk_result_t	elk_endpoint_check(elk_t* ctx, const elk_endpoint_options_t* options);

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
ELK_API elk_result_t	elk_probe(const elk_endpoint_options_t* options, uint8_t unit_id,
					     uint32_t timeout_ms);

/**
 * @brief Milliseconds of a monotonic clock, the one the endpoints use for timeouts and faults.
 *
 * Only differences are meaningful; it never jumps when the wall clock is changed.
 *
 * @return The current time in milliseconds.
 */
ELK_API uint64_t	elk_now_ms(void);

/**
 * @brief Computes the RTU timing an endpoint would use.
 * @param baud Baud rate; 0 = unknown.
 * @param frame_gap_ms Explicit inter-frame gap; 0 = derive it.
 * @param t35_us Receives the Modbus t3.5 in microseconds (0 when @p baud is 0); may be NULL.
 * @param gap_ms Receives the inter-frame gap in milliseconds: @p frame_gap_ms if nonzero, else
 *        derived from @p baud, else 20; may be NULL.
 */
ELK_API void		elk_rtu_timing(uint32_t baud, uint32_t frame_gap_ms,
					  uint32_t* t35_us, uint32_t* gap_ms);

/** @brief The ADU format of a captured frame, for elk_decode_frame(). */
enum elk_framing_t
{
	ELK_FRAMING_AUTO,	/**< detect it: ':' and a valid LRC is ASCII, protocol id 0 and a matching length is MBAP, a valid CRC is RTU */
	ELK_FRAMING_MBAP,	/**< Modbus TCP/UDP: 7-byte MBAP header and PDU */
	ELK_FRAMING_RTU,	/**< address, PDU, CRC (low byte first) */
	ELK_FRAMING_ASCII,	/**< ':', hex of address, PDU and LRC, CR LF */
};

/** @brief Whether a captured PDU is a request or a response, for elk_decode_frame(). */
enum elk_direction_t
{
	ELK_DIRECTION_AUTO,		/**< infer it from the length and the byte count */
	ELK_DIRECTION_REQUEST,
	ELK_DIRECTION_RESPONSE,
};

/** @brief Output buffer size that always holds the decoding of one frame (text or JSON, even an ambiguous one). */
#define ELK_DECODE_BUFFER_SIZE	65536

/**
 * @brief Decodes one captured Modbus frame into readable text or one JSON object.
 *
 * The output lists the ADU fields (MBAP transaction/protocol/length/unit, RTU or ASCII address and
 * CRC or LRC with whether it matches), the function code and its name, the direction, and every
 * field of the PDU of each function code elk supports (sub-function names, file records,
 * device identification objects, CANopen, exception names); other function codes print their data
 * raw. With ELK_FRAMING_AUTO or ELK_DIRECTION_AUTO the output says why it chose; a frame
 * valid in several framings prints each candidate. A damaged frame (bad checksum, wrong length,
 * truncated fields) still prints every field that could be read, then lists the problems in
 * `errors` (and `ok` is false). Values an endpoint would refuse are listed in `warnings`. The offsets
 * in messages count bytes of the frame (of the decoded bytes for ASCII). The text is JSON when
 * @p json is true: compact, one object, no trailing newline; the text format ends each line with a
 * newline. It needs no context, does not allocate and may be called from any thread.
 *
 * @param data The frame bytes (for ASCII the characters, `:` first).
 * @param size Bytes in @p data, at most 4096.
 * @param framing The ADU format, or ELK_FRAMING_AUTO.
 * @param direction Request or response, or ELK_DIRECTION_AUTO.
 * @param json true for a JSON object, false for text.
 * @param out Receives the NUL-terminated output.
 * @param cap Size of @p out; ELK_DECODE_BUFFER_SIZE always suffices.
 * @param len Receives the output length without the NUL.
 * @return ELK_OK; ELK_ERR_FRAME if the frame is malformed (the output is complete);
 *         ELK_ERR_NOMEM if @p out was too small (the output is cut); ELK_ERR_INVALID for
 *         NULL arguments, @p cap 0 or @p size above 4096.
 */
ELK_API elk_result_t	elk_decode_frame(const uint8_t* data, size_t size, elk_framing_t framing,
						    elk_direction_t direction, bool json, char* out,
						    size_t cap, size_t* len);

/** @brief Results of elk_endpoint_step(). */
enum
{
	ELK_STEP_CONTINUE = 0,	/**< keep stepping */
	ELK_STEP_DONE     = 1,	/**< stopped, or the byte-stream peer went away */
	ELK_STEP_ERROR    = 2,	/**< poll failed */
};

/**
 * @brief Runs one poll iteration: accepts, reads, answers and writes whatever is ready.
 *
 * Call it in a loop, interleaved with your own work.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param max_wait_ms Longest time to block: 0 = do not block, -1 = until the endpoint's next
 *        deadline (at most 1 s).
 * @return A ELK_STEP_* value.
 */
ELK_API int		elk_endpoint_step(elk_t* ctx, const char* endpoint, int max_wait_ms);

/** @brief Event bits of elk_poll_fd_t.events. */
enum
{
	ELK_POLL_IN  = 1,	/**< wait until the descriptor is readable */
	ELK_POLL_OUT = 2,	/**< wait until the descriptor is writable */
};

/**
 * @brief One descriptor a host event loop must watch for an endpoint, see elk_endpoint_poll_fds().
 *
 * `fd` is a file descriptor on POSIX and a SOCKET on Windows, carried in 64 bits either way.
 */
struct elk_poll_fd_t
{
	uint64_t	fd;		/**< descriptor (POSIX) or SOCKET (Windows); never an invalid one */
	uint32_t	events;		/**< ELK_POLL_IN and/or ELK_POLL_OUT */
};

/**
 * @brief Tells what to wait on before the next elk_endpoint_step(), so a host event loop (asyncio,
 *        libuv, GLib, ...) can wait itself instead of blocking in a step.
 *
 * Fills @p out with the descriptors the endpoint is waiting for now (listeners, client
 * connections, the datagram socket or serial fd, and those of its HTTP endpoint) and
 * @p timeout_ms with the longest the host may wait: the next deadline of the endpoint (idle
 * timeouts, delayed responses, frame timing; at most 1000). When any descriptor is ready or the
 * timeout elapsed, call elk_endpoint_step(endpoint, 0), which then does not block. The set
 * changes with the connections, so ask again before every wait. The timeout is 0 when the
 * endpoint was asked to stop or has finished, so that the next step reports ELK_STEP_DONE.
 * The call does no I/O and, like the other calls, holds the context lock.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param out Receives the descriptors; may be NULL when @p cap is 0.
 * @param cap Entries of @p out.
 * @param count Receives the number of descriptors; when it is above @p cap nothing was copied
 *        and the result is ELK_ERR_INVALID (retry with a larger array; 64 entries always fit one endpoint).
 * @param timeout_ms Receives the timeout in milliseconds.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument or too small an array.
 */
ELK_API elk_result_t	elk_endpoint_poll_fds(elk_t* ctx, const char* endpoint, elk_poll_fd_t* out,
						       size_t cap, size_t* count, int* timeout_ms);

/**
 * @brief Asks the endpoint to stop; the next step returns ELK_STEP_DONE.
 *
 * Async-signal-safe and lock-free: it finds the endpoint by id without the context lock (do not
 * remove the endpoint at the same time) and only sets a flag, so it may come from any thread or a
 * signal handler. A step that is waiting for I/O notices within one second (at most the
 * @p max_wait_ms of that step, or the next timer of the endpoint, if shorter).
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 */
ELK_API void		elk_endpoint_stop(elk_t* ctx, const char* endpoint);

/**
 * @brief Makes SIGINT and SIGTERM (Ctrl-C on a console) stop the endpoint @p endpoint of the
 *        context held in *slot, and ignores SIGPIPE.
 *
 * The handler calls elk_endpoint_stop() for that id, and does nothing while *slot is NULL or no
 * endpoint has the id, so the host may install it before creating the endpoint and store the
 * context afterwards. The id is copied. Process-wide: the library installs no handlers unless
 * this is called, and the slot must stay valid for the life of the process.
 * @param slot Host variable that holds the context.
 * @param endpoint Id of the endpoint to stop.
 */
ELK_API void		elk_stop_on_signals(elk_t* volatile* slot, const char* endpoint);

/**
 * @brief Runs one frame of the context: moves every device to the current time and runs one poll
 *        iteration of every live endpoint with a single wait.
 *
 * Like elk_endpoint_step(), but one call serves all live endpoints, so a host (or
 * elk_run()) can drive TCP, UDP, serial and other endpoints from one thread. Every device of
 * the context ticks in the same call, whether an endpoint serves it or not, so devices never
 * depend on requests to advance. An endpoint that stopped or whose byte-stream peer went away
 * is skipped from then on. Everything said for elk_endpoint_step() about threads applies to the
 * whole context.
 *
 * @param ctx Context.
 * @param max_wait_ms Longest time to block: 0 = do not block, -1 = until the nearest deadline of
 *        any endpoint or remote (at most 1 s). A context with devices waits at most 10 ms either
 *        way, and with no endpoint it still waits that long, so a frame loop keeps ticking. The
 *        remotes of the context are served with or without endpoints and devices.
 * @return ELK_STEP_CONTINUE while some endpoint is live, or, with no endpoint, while the context
 *         has devices or remotes,
 *         ELK_STEP_DONE once every endpoint has stopped or finished (also with none of the three),
 *         ELK_STEP_ERROR if a wait failed.
 */
ELK_API int		elk_step(elk_t* ctx, int max_wait_ms);

/**
 * @brief elk_endpoint_poll_fds() for the whole context: the descriptors of every live endpoint and
 *        the nearest deadline, to be followed by elk_step(ctx, 0).
 *
 * The descriptors include those of the remotes, with or without endpoints. The timeout also
 * honours the register view of the context (see elk_set_tui()), which elk_step() draws.
 * It is 0 when the next elk_step() returns ELK_STEP_DONE, at most 10 ms when the context has
 * devices, with or without endpoints, so that a host loop ticks them as often as elk_run() does,
 * and otherwise the next deadline of the endpoints and remotes (at most 1 s). The descriptors of
 * one context never exceed 512.
 *
 * @param ctx Context.
 * @param out Receives the descriptors; may be NULL when @p cap is 0.
 * @param cap Entries of @p out.
 * @param count Receives the number of descriptors (see elk_endpoint_poll_fds()).
 * @param timeout_ms Receives the timeout in milliseconds.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument or too small an array.
 */
ELK_API elk_result_t	elk_poll_fds(elk_t* ctx, elk_poll_fd_t* out, size_t cap,
						size_t* count, int* timeout_ms);

/**
 * @brief Steps the whole context in frames of at most 10 ms until stopped, then closes the
 *        transports.
 *
 * A frame runs one elk_step(): every device of the context ticks and every live endpoint is
 * polled, so devices advance and remotes are served with or without endpoints until elk_stop()
 * or a signal. With no endpoint it logs a warning and keeps doing both.
 * Still call elk_remove_endpoint() or elk_destroy() afterwards.
 * @param ctx Context.
 * @return 0 after a clean stop, 1 on a poll error.
 */
ELK_API int		elk_run(elk_t* ctx);

/**
 * @brief Turns the terminal UI of the context on, changes its interval, or turns it off.
 *
 * The terminal UI is the CLI counterpart of the web UI (`elk --web`): while it is on,
 * elk_step() and elk_run() show the point values of every device of the context every
 * interval_ms. On a terminal that is one table redrawn in place, with the log lines in a pane
 * below it; otherwise (a pipe, a file, or a JSON log format) the full snapshot is printed as
 * text or JSON lines, then only the changes. It belongs to the context, not to an endpoint, so
 * a config with no (endpoint ...) shows its devices too.
 *
 * @param ctx Context.
 * @param interval_ms 0 turns it off; otherwise 10 to 60000 milliseconds.
 * @return ELK_OK, ELK_ERR_INVALID for a NULL context or an interval out of range, or
 *         ELK_ERR_NOMEM if the view buffers cannot be allocated.
 */
ELK_API elk_result_t	elk_set_tui(elk_t* ctx, uint32_t interval_ms);

/**
 * @brief Asks every endpoint of the context to stop and ends its device simulation; the next
 *        elk_step() returns ELK_STEP_DONE.
 *
 * Async-signal-safe, like elk_endpoint_stop(). It ends the run under way, not the context: the
 * stop is used up by the elk_step() that reports it (or by elk_run() when it returns), so a later
 * elk_step() or elk_run() ticks the devices again and serves endpoints created since. Endpoints
 * that were running stay stopped; close them and create new ones. A stop that comes before the
 * run (a signal during start-up) still ends the next one at once.
 * @param ctx Context.
 */
ELK_API void		elk_stop(elk_t* ctx);

/**
 * @brief Makes SIGINT and SIGTERM (Ctrl-C on a console) call elk_stop() on the context held
 *        in *slot, and ignores SIGPIPE.
 *
 * Does nothing while *slot is NULL. Process-wide, like elk_stop_on_signals(), which it may be
 * combined with; the slot must stay valid for the life of the process.
 * @param slot Host variable that holds the context to stop.
 */
ELK_API void		elk_stop_context_on_signals(elk_t* volatile* slot);

/**
 * @brief Steps until stopped or the byte-stream peer goes away, then closes the transport.
 *
 * Still call elk_remove_endpoint() afterwards to release the handle.
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @return 0 after a clean stop, 1 on a poll error.
 */
ELK_API int		elk_endpoint_run(elk_t* ctx, const char* endpoint);

/**
 * @brief Removes an endpoint: closes the transport and releases the handle.
 *
 * Client connections are dropped; fds you passed in are left open. The slot is reused by the next
 * elk_endpoint_create(). The handle is invalid afterwards. The devices of the endpoint stay in the
 * context.
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 */
ELK_API void		elk_remove_endpoint(elk_t* ctx, const char* endpoint);

/**
 * @brief Renders the endpoint's metrics in the Prometheus text format.
 *
 * The same text the HTTP endpoint serves on /metrics, for a host that exports metrics itself.
 * Counters start at zero when the endpoint is created.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param out Buffer for the text.
 * @param size Size of @p out; 32 KiB is enough for 16 devices.
 * @return Length of the NUL-terminated text, or 0 if @p size is too small or @p endpoint is NULL.
 */
ELK_API size_t	elk_endpoint_metrics(elk_t* ctx, const char* endpoint, char* out, size_t size);

/**
 * @brief Returns the running endpoints of a context, in creation order.
 *
 * Lets a host list what runs, including endpoints built by code it did not write (a config, a
 * plugin, the browser playground).
 *
 * @param ctx Context.
 * @param index Position, from 0.
 * @return The id of the endpoint, or NULL past the last one.
 */
ELK_API const char*	elk_endpoint_at(elk_t* ctx, size_t index);

/**
 * @brief Returns a device an endpoint serves.
 *
 * The devices are the ones assigned to the endpoint's id when it was created, in the order of the
 * context; assignments made or dropped later do not change them.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param index Position, from 0.
 * @return The device, or NULL past the last one or for a removed endpoint.
 */
ELK_API const char*	elk_endpoint_device_at(elk_t* ctx, const char* endpoint, size_t index);

/**
 * @brief Returns the options an endpoint was created with.
 *
 * Strings are borrowed from the endpoint and live until elk_remove_endpoint(); `fd` is -1.
 * An endpoint created with `port` 0 (or `http_port` 0 with an HTTP address) reports the port the OS
 * picked, in every TCP-family and UDP mode, with or without TLS; a restart fault reopens it on that
 * port. Use it to avoid picking a free port, closing it and hoping nobody takes it before the
 * endpoint binds.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param out Receives the options.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument.
 */
ELK_API elk_result_t	elk_endpoint_options(elk_t* ctx, const char* endpoint, elk_endpoint_options_t* out);

/**
 * @brief Returns the PTY slave path of a *_PTY mode endpoint.
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @return The path, borrowed from the endpoint, or NULL in other modes.
 */
ELK_API const char*	elk_endpoint_pty_name(elk_t* ctx, const char* endpoint);

/** @brief Which way a frame seen by a frame hook was going. */
enum elk_frame_direction_t
{
	ELK_FRAME_RECEIVED,	/**< a request frame, before it is validated or decoded */
	ELK_FRAME_SENT,	/**< a response frame, before it is written or queued */
};

/**
 * @brief A transport frame, as seen by a frame hook.
 *
 * `data` is the frame as it travels on the wire: the MBAP ADU (7-byte header plus PDU) in
 * ELK_TRANSPORT_TCP and ELK_TRANSPORT_UDP, the RTU frame (unit id, PDU, CRC) in the RTU modes, and the
 * ASCII frame from the colon through CR LF in the ASCII modes. The hook may rewrite the bytes in
 * place. New fields are appended, so older code that ignores them still works.
 */
struct elk_frame_t
{
	elk_frame_direction_t direction;	/**< received or sent */
	elk_transport_t	transport;		/**< transport of the endpoint */
	const char*	peer;		/**< client text as in the request log line ("ip:port"); "" on a serial byte stream; valid only during the call */
	uint8_t*	data;		/**< frame bytes; rewrite in place */
	size_t		len;		/**< bytes in `data` */
	size_t		capacity;	/**< most bytes `data` can hold: 260 (MBAP), 256 (RTU), 513 (ASCII) */
};

/**
 * @brief Frame hook: sees every transport frame an endpoint receives or sends and may rewrite or drop it.
 *
 * It runs on the thread that steps the endpoint, may call the `elk_device_*` functions, must not
 * close or step the endpoint, and must not block. The frame and `peer` are valid only during the call.
 *
 * @param user Pointer given to elk_endpoint_set_frame_hook().
 * @param ctx Context.
 * @param endpoint Id of the endpoint that handled the frame.
 * @param frame The frame; rewrite `data` in place (up to `capacity` bytes).
 * @return The new frame length: @p frame->len to pass it on (rewritten or not), another length up
 *         to `capacity` for a rewritten frame of that size, or 0 to drop the frame. A length above
 *         `capacity` drops the frame and logs a warning.
 */
typedef size_t (*elk_frame_fn)(void* user, elk_t* ctx, const char* endpoint, elk_frame_t* frame);

/**
 * @brief Installs (or, with @p fn NULL, removes) the frame hook of an endpoint.
 *
 * pymodbus offers `trace_packet`; this shows each frame the transport receives and sends, so a host
 * can log traffic, rewrite a request or answer (a changed address, a corrupted checksum) or drop it.
 *
 * Received frames: called once per complete frame as the transport delimits it, before any validation
 * or decoding: the MBAP ADU for TCP (also with TLS, as plaintext) and UDP (every datagram that is
 * not empty or oversized, whether or not it is well formed), the RTU frame for the RTU modes
 * (on byte streams and RTU-over-TCP only frames whose CRC is valid reach the hook, because the CRC is
 * what delimits them; a UDP datagram is passed whole), the ASCII frame from the colon through CR LF
 * for the ASCII modes. Bytes the framer discards before a frame exists (resynchronization garbage,
 * partial-frame timeouts, CR/LF/space between frames) are not shown. The length the hook returns
 * replaces the frame length, and the rewritten bytes are then validated and decoded exactly as if
 * they had arrived (a hook can corrupt a CRC, change an address or a unit id). A TCP frame whose
 * rewritten MBAP header is malformed is ignored and counted as rejected, and the connection stays open.
 * Returning 0 drops the frame: it counts as never received (no processing, no counters, no response).
 *
 * Sent frames: called once per complete response frame, after fault injection (a corrupt fault is
 * already applied) and just before it is written or queued; with a delay fault the hook runs when
 * the response is built, not when the delayed bytes leave. It is not called when there is no
 * response (broadcast, drop fault, listen-only, bad CRC, ...). Returning 0 drops the response: nothing is
 * sent, the TCP connection stays open, and the metrics already recorded for the request are unchanged.
 *
 * The frame holds at most `capacity` bytes (the transport buffer: 260 for MBAP, 256 for RTU, 513 for
 * ASCII), so a rewrite may lengthen it up to that. HTTP endpoint traffic is not shown. An endpoint has
 * one hook; a new one replaces it. The hook is not part of a config and is forgotten when the endpoint
 * is closed.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param fn Hook, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, or ELK_ERR_INVALID if @p endpoint is NULL or already closed. The message
 *         is in elk_last_error() of the endpoint's context.
 */
ELK_API elk_result_t	elk_endpoint_set_frame_hook(elk_t* ctx, const char* endpoint, elk_frame_fn fn, void* user);

/** @brief Why a client connection closed, as seen by a connection hook. */
enum elk_close_reason_t
{
	ELK_CLOSE_NONE,		/**< not a close event: the connection opened */
	ELK_CLOSE_PEER,		/**< the client closed it (end of stream or hang-up) */
	ELK_CLOSE_IDLE_TIMEOUT,	/**< no traffic for the endpoint's idle timeout */
	ELK_CLOSE_DISCONNECT_FAULT,	/**< a disconnect fault fired */
	ELK_CLOSE_TLS,		/**< TLS setup failed, or the handshake failed or timed out */
	ELK_CLOSE_ENDPOINT_STOP,	/**< the endpoint was closed while the client was connected */
	ELK_CLOSE_ERROR,		/**< socket error, or a protocol violation (bad MBAP header, full receive buffer) */
	ELK_CLOSE_RESTART_FAULT,	/**< an endpoint restart fault fired */
};

/**
 * @brief A client connection opening or closing, as seen by a connection hook.
 *
 * New fields are appended, so older code that ignores them still works.
 */
struct elk_connection_t
{
	bool		connected;	/**< true when the connection opened, false when it closed */
	uint64_t	id;		/**< per-endpoint id, the same in the open and the close event, never reused by the endpoint */
	elk_transport_t	transport;		/**< transport of the endpoint */
	const char*	peer;		/**< client text as in the log lines ("ip:port"); valid only during the call */
	elk_close_reason_t reason;	/**< why it closed; ELK_CLOSE_NONE for an open event */
};

/**
 * @brief Connection hook: told when a client connects to or leaves an endpoint.
 *
 * It runs on the thread that steps (or closes) the endpoint with the context lock held, may call
 * `elk_*` functions, must not block, and must not close or step the endpoint. The event and `peer`
 * are valid only during the call.
 *
 * @param user Pointer given to elk_endpoint_set_connection_hook().
 * @param ctx Context.
 * @param endpoint Id of the endpoint the client belongs to.
 * @param event The event.
 */
typedef void (*elk_connection_fn)(void* user, elk_t* ctx, const char* endpoint, const elk_connection_t* event);

/**
 * @brief Installs (or, with @p fn NULL, removes) the connection hook of an endpoint.
 *
 * The counterpart of the frame hook, like pymodbus `trace_connect`. It is called for the connection
 * oriented transports ELK_TRANSPORT_TCP (also with TLS), ELK_TRANSPORT_RTU_TCP and ELK_TRANSPORT_ASCII_TCP;
 * on the others (UDP, serial, PTY, fd) there are no connections, so installing it succeeds and it
 * never fires.
 *
 * An open event is sent when the endpoint accepts the socket, before any data or TLS handshake. A client
 * refused for lack of slots is never accepted and is not reported. A close event follows exactly once
 * for every connection announced, with the reason: a TLS handshake failure or timeout closes with
 * ELK_CLOSE_TLS (after the open event), and closing the endpoint (elk_remove_endpoint(),
 * elk_destroy(), the end of elk_run()) reports every still connected client with
 * ELK_CLOSE_ENDPOINT_STOP. Connections open when the hook is installed are not announced and
 * produce no close event; a hook removed before a close misses it. An endpoint has one hook; a new one
 * replaces it, and it is forgotten when the endpoint is closed.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param fn Hook, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, or ELK_ERR_INVALID if @p endpoint is NULL or already closed.
 */
ELK_API elk_result_t	elk_endpoint_set_connection_hook(elk_t* ctx, const char* endpoint, elk_connection_fn fn, void* user);

/* ---- Remotes ---- */

/**
 * @brief State and counters of one remote, see elk_remote_info().
 *
 * `ok` is true while the last request of the remote got a reply (a Modbus exception counts: the
 * PLC answered). `age_ms` is the time since that reply, meaningful only when `has_replied`.
 */
struct elk_remote_info_t
{
	char		name[32];	/**< name actions use, e.g. "plc" */
	char		endpoint[96];	/**< where it is, e.g. "tcp 127.0.0.1:4242" or "rtu /dev/ttyUSB0" */
	uint8_t		unit_id;	/**< unit id of calls that do not name one */
	bool		ok;		/**< the last request got a reply */
	bool		has_replied;	/**< a reply has arrived at least once */
	uint64_t	age_ms;		/**< milliseconds since the last reply; 0 when has_replied is false */
	uint64_t	sent;		/**< requests started */
	uint64_t	replied;	/**< requests answered without an exception */
	uint64_t	failed;		/**< timeouts, connection errors, malformed replies and exceptions */
	uint64_t	dropped;	/**< requests refused because the queue was full */
	uint32_t	queued;		/**< requests waiting behind the one in flight (the queue holds 16) */
	char		last_error[256]; /**< why the last failed request failed; "" when it did not */
};

/** @brief Where an endpoint or a remote is. */
enum elk_state_t
{
	ELK_STATE_STARTING,	/**< nothing seen yet: a remote that was not asked or has not failed, a broker not yet reached */
	ELK_STATE_UP,		/**< an endpoint serves; a remote's last request got a reply, or the broker accepted the session */
	ELK_STATE_DOWN,		/**< an endpoint closed by a restart fault; a remote whose request failed or whose broker connection is lost */
	ELK_STATE_STOPPED,	/**< an endpoint that was stopped */
};

/** @brief The kinds of object that elk_list() lists and elk_health_at() reads. */
enum elk_object_kind_t
{
	ELK_OBJECT_ENDPOINT,	/**< an endpoint, in the order of elk_endpoint_at() */
	ELK_OBJECT_REMOTE,	/**< a remote, in the order of elk_remote_info_at() */
	ELK_OBJECT_DEVICE,	/**< a device; elk_list() only */
	ELK_OBJECT_POINT,	/**< a named point of a device; elk_list() only */
	ELK_OBJECT_CUSTOM_FAULT,	/**< a custom fault of a device; elk_list() only */
};

/**
 * @brief The health of one endpoint or remote, see elk_health_at().
 *
 * The state is what the context saw on its last step or at the call. A remote that is never
 * asked anything stays ELK_STATE_STARTING, since no request has failed or been answered.
 */
struct elk_health_t
{
	elk_object_kind_t kind;		/**< endpoint or remote */
	char		name[32];	/**< endpoint id or remote name */
	elk_state_t	state;		/**< where it is */
	uint64_t	since_ms;	/**< milliseconds in this state */
	uint64_t	changes;	/**< state changes since it was created; leaving ELK_STATE_STARTING is the first */
	char		detail[256];	/**< why it is down or stopped; "" when up */
};

/** @brief One change of state of an endpoint or a remote, see elk_set_state_hook(). */
struct elk_state_change_t
{
	elk_object_kind_t kind;		/**< endpoint or remote */
	const char*	name;		/**< endpoint id or remote name; valid only during the call */
	elk_state_t	from;		/**< the state it left; ELK_STATE_STARTING for the first change */
	elk_state_t	to;		/**< the state it entered */
	uint64_t	changes;	/**< state changes of this object so far, this one included (the same count as elk_health_t) */
	const char*	detail;		/**< why it is down or stopped, "" when up; valid only during the call */
};

/**
 * @brief State hook: told when an endpoint or a remote changes state.
 *
 * It runs on the thread that noticed the change (the one stepping the context, or the one that
 * called elk_health_at()) with the context lock held. It may call `elk_*`
 * functions that read, must not block, and must not step, close or remove an endpoint or a remote.
 * The change and its strings are valid only during the call.
 *
 * @param user Pointer given to elk_set_state_hook().
 * @param change The change.
 */
typedef void (*elk_state_fn)(void* user, const elk_state_change_t* change);

/**
 * @brief Reads the health of the @p index-th endpoint or remote (the same order as elk_endpoint_at()
 *        and elk_remote_info_at()).
 *
 * A test that pulls one link sees that object go ELK_STATE_DOWN while the others stay up.
 *
 * @param ctx Context.
 * @param kind Endpoints or remotes.
 * @param index Position, from 0.
 * @param out Receives the health.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument, a kind that is not listed or an index past the last.
 */
ELK_API elk_result_t	elk_health_at(const elk_t* ctx, elk_object_kind_t kind, size_t index, elk_health_t* out);

/** @brief Options of elk_endpoint_restart(); all zero is the default. */
struct elk_restart_options_t
{
	bool		reset;		/**< also start the counters and the state history afresh; false keeps them */
};

/**
 * @brief Closes an endpoint and opens it again with the options it was created with.
 *
 * Every client connection and the listener, socket or line close and open again on the same address
 * and port (a port 0 request keeps the port the OS picked), so a client sees a server that went away and
 * came back. It also revives an endpoint that was stopped. The faults set on the endpoint, its hooks and the
 * devices it serves stay. The counters of `/metrics` and the state history of elk_health_at() stay unless
 * @p options asks to reset them; the state hook hears `up` to `stopped` and back to `up`.
 *
 * The step of an endpoint that waits on another thread has the context lock released, so, like
 * elk_remove_endpoint(), this must not run while such a step is in progress: call it from the stepping
 * thread between steps, or stop and join that thread first. A TLS endpoint needs its certificate files again.
 *
 * @param ctx Context.
 * @param endpoint Id of the endpoint.
 * @param options Options, or NULL for the defaults.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL or removed endpoint, or the error elk_endpoint_create()
 *         gives for the listen or serial failure. After a failure the endpoint stays closed (state
 *         `stopped`); restart it again or remove it. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_endpoint_restart(elk_t* ctx, const char* endpoint, const elk_restart_options_t* options);

/**
 * @brief Installs (or, with @p fn NULL, removes) the state hook of a context.
 *
 * The hook is called once for every change of state of every endpoint and remote of the context,
 * the first one (leaving ELK_STATE_STARTING) included, so a program need not poll elk_health_at().
 * A change is noticed when the context steps or when elk_health_at() reads the state, not at the
 * moment elk_endpoint_stop() or a signal handler runs (they never lock); one shorter than a step can
 * be missed, as with elk_health_at(). Removing an endpoint or a remote reports nothing. A context has one hook; a new one
 * replaces it. Changes that happened before it was installed are not reported; read them with
 * elk_health_at().
 *
 * @param ctx Context.
 * @param fn Hook, or NULL to remove it.
 * @param user Passed back to @p fn.
 * @return ELK_OK, or ELK_ERR_INVALID if @p ctx is NULL.
 */
ELK_API elk_result_t	elk_set_state_hook(elk_t* ctx, elk_state_fn fn, void* user);

/** @brief The name of a state: "starting", "up", "down" or "stopped". */
ELK_API const char*	elk_state_name(elk_state_t state);

/**
 * @brief Declares a remote: a real PLC the context is the master of (the `(remote ...)` form of a config).
 *
 * Point actions and machines of a config then reach it with `remote-write`, `remote-read`,
 * `remote-ok?` and `remote-age-ms`; a program queues the same requests with elk_remote_write()
 * and elk_remote_read() (from a hook too) and reads the state with elk_remote_info(). Requests are
 * queued (16 per remote), sent one at a time and completed on later steps of the context's wait
 * loop: nothing ever blocks an endpoint. The client connects lazily and reconnects after a failure.
 *
 * The options are those of elk_client_open() (TLS and serial lines included); network transports
 * need an IP literal as host, since a name would be resolved while the endpoints wait. A remote
 * lives until elk_remove_remote() or elk_destroy().
 *
 * @param ctx Context.
 * @param name 1 to 31 letters, digits, '.', '-' or '_'; unique in the context.
 * @param options Client settings; strings are copied.
 * @param unit_id Unit id used by calls that do not name one: 1-255 in the MBAP modes, 1-247 in
 *        the RTU and ASCII modes.
 * @return ELK_OK, ELK_ERR_INVALID (bad name, duplicate, more than ELK_MAX_REMOTES,
 *         invalid options, host that is not an IP address, bad unit id), ELK_ERR_UNSUPPORTED or
 *         ELK_ERR_NOMEM. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_context_add_remote(elk_t* ctx, const char* name,
							  const elk_client_options_t* options,
							  uint8_t unit_id);

/**
 * @brief Removes the remote called @p name: closes its connection or publisher.
 *
 * Requests still waiting for it are dropped, and a gateway request in flight is answered with
 * exception 0x0A (gateway path unavailable). The other remotes keep their position
 * in elk_remote_info_at(), shifted only by the one removed.
 *
 * @param ctx Context.
 * @param name Remote name.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument, an unknown name, or a remote a device
 *         still uses (as its gateway, or in a machine, point action or custom fault of a config);
 *         remove that device first. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_remove_remote(elk_t* ctx, const char* name);

/**
 * @brief Returns how many remotes the context has (declared in config files or with elk_context_add_remote()).
 * @param ctx Context.
 * @return The count.
 */
ELK_API size_t		elk_remote_count(const elk_t* ctx);

/**
 * @brief Reads the state of the remote called @p name.
 * @param ctx Context.
 * @param name Remote name.
 * @param out Receives the state.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument or an unknown name.
 */
ELK_API elk_result_t	elk_remote_info(const elk_t* ctx, const char* name,
						   elk_remote_info_t* out);

/**
 * @brief Reads the state of remote number @p index, in declaration order.
 * @param ctx Context.
 * @param index Below elk_remote_count().
 * @param out Receives the state.
 * @return ELK_OK, or ELK_ERR_INVALID for a NULL argument or an index out of range.
 */
ELK_API elk_result_t	elk_remote_info_at(const elk_t* ctx, size_t index,
						      elk_remote_info_t* out);

/**
 * @brief Queues a write of one value of a remote; it is sent, not awaited.
 *
 * The host counterpart of the `remote-write` statement: it never blocks, so a hook or a point
 * callback may call it (for example a written hook or an on-write callback that forwards a
 * client write to the PLC). The target and the value are the ones of elk_client_write(): over
 * Modbus a coil is one function code 05 write, a 16-bit register one function code 06 write and
 * a 32- or 64-bit type one function code 16 write of 2 or 4 registers, laid out by the type and
 * the orders of the target. The value is of the type of the target and nothing is converted. A
 * remote carries numbers as doubles, so a 64-bit integer above 2^53 is refused, and a string cannot
 * be sent. The writes of one remote are sent in the order they were queued; the reply is only
 * counted (elk_remote_info()).
 *
 * @param ctx Context.
 * @param name Remote name.
 * @param target What to write, and where: `device` is the unit id to address (ELK_MODBUS_UNIT(), 1-247), or
 *        none for the remote's own unit id; the table must be ELK_COIL or ELK_HOLDING.
 * @param value The value, of the type of @p target (a bool for a coil).
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown remote, an MQTT publisher remote (it takes
 *         no requests), a bad target, a value of another type or a full queue
 *         (16 requests; the request is dropped and counted). The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_remote_write(elk_t* ctx, const char* name, const elk_target_t* target,
						    const elk_value_t* value);

/**
 * @brief Queues a read of one value of a remote; the reply is stored in a point of a device when it arrives.
 *
 * The host counterpart of the `remote-read` statement: it never blocks, so an access hook or an
 * on-read callback may call it (to refresh a point from the PLC, the client getting the previous
 * reply). The reply arrives on a later step of the context and is stored like a host write: the
 * point freezes as after a client write (a ramp or other behaviour stops) and no hook or point
 * callback runs. The registers are decoded with the type and the orders of the target and stored
 * as a number, so a 64-bit integer above 2^53 loses precision. A reply that is an exception, a
 * timeout or a connection error stores nothing.
 *
 * @param ctx Context.
 * @param name Remote name.
 * @param target What to read, and where: `device` is the unit id to address (ELK_MODBUS_UNIT(), 1-247), or
 *        none for the remote's own unit id; a string type is refused.
 * @param device Name of the device (of this context) that receives the value.
 * @param point Name of the point that receives it: a mapped point, not a string, in a coil or
 *        discrete input table for a bit, in a register table for a register.
 * @return ELK_OK, or ELK_ERR_INVALID for an unknown remote, an MQTT publisher remote, a bad target, a missing or
 *         mismatched point or a full queue. The message is in elk_last_error().
 */
ELK_API elk_result_t	elk_remote_read(elk_t* ctx, const char* name, const elk_target_t* target,
						   const char* device, const char* point);

/* ---- Logging (process-wide) ---- */

/** @brief Log levels; a level drops every line below it. */
enum elk_log_level_t
{
	ELK_LOG_DEBUG,
	ELK_LOG_INFO,
	ELK_LOG_WARN,
	ELK_LOG_OFF,		/**< no logging */
};

/**
 * @brief Log sink, see elk_set_log_sink().
 * @param user The pointer given to elk_set_log_sink().
 * @param level Level of the line.
 * @param message The line, without a trailing newline; valid only during the call.
 */
/** @brief Log line format. */
enum elk_log_format_t
{
	ELK_LOG_TEXT,	/**< timestamp, level and message (default) */
	ELK_LOG_JSON,	/**< one JSON object per line, with event fields for requests */
};

/** @brief Receives one log line; `user` is the pointer given at registration. */
typedef void (*elk_log_fn)(void* user, elk_log_level_t level, const char* message);

/**
 * @brief Sends log lines to a function instead of stderr.
 *
 * Process-wide. Lines are truncated to 1023 bytes and delivered synchronously on the thread that
 * logs.
 *
 * @param fn Sink; NULL restores the default (timestamped INFO/WARN lines on stderr).
 * @param user Passed to @p fn unchanged.
 */
ELK_API void		elk_set_log_sink(elk_log_fn fn, void* user);

/**
 * @brief Sets the process-wide log level; lines below it are dropped.
 * @param level New level; the default is ELK_LOG_INFO.
 */
ELK_API void		elk_set_log_level(elk_log_level_t level);

/**
 * @brief Sets the process-wide log line format.
 *
 * In ELK_LOG_JSON each line is an object with `ts`, `level` and `msg`; request lines (DEBUG)
 * add `event`, `transport`, `peer`, `unit`, `fc`, `result`, `exception`, `latency_ms` and
 * `faults`. A log sink receives the whole JSON object as its message.
 * @param format New format; the default is ELK_LOG_TEXT.
 */
ELK_API void		elk_set_log_format(elk_log_format_t format);

/* ---- Client ---- */

/** @brief A Modbus client: one connection to one endpoint. See elk_client_open(). */
typedef struct elk_client_t		elk_client_t;

/**
 * @brief Client settings. A zeroed struct is the default: TCP to 127.0.0.1:1502, 1000 ms timeout, no
 *        retries, 8N1, TLS verified. Fields a transport does not use are ignored.
 *
 * Modes: ELK_TRANSPORT_TCP, ELK_TRANSPORT_UDP, ELK_TRANSPORT_RTU_TCP, ELK_TRANSPORT_RTU_UDP,
 * ELK_TRANSPORT_ASCII_TCP and ELK_TRANSPORT_ASCII_UDP use address and port; ELK_TRANSPORT_RTU_DEVICE and
 * ELK_TRANSPORT_ASCII_DEVICE use the serial line fields. Every other mode is rejected.
 *
 * ELK_TRANSPORT_MQTT makes an MQTT 3.1.1 client of a broker at address and port (port 0 is 1883, or 8883 with
 * tls_enabled; username and password log in): it is used with elk_client_read() and elk_client_write() only (the target is the
 * topic in the MQTT id), the Modbus calls fail with ELK_ERR_INVALID. `retries` and `byte_timeout_ms` do not apply to it.
 *
 * TLS (ELK_TRANSPORT_TCP and ELK_TRANSPORT_MQTT clients, a build with TLS): set tls_enabled; the server certificate is checked
 * against tls_ca_file (the system trust store when NULL) and tls_server_name (address when NULL), and
 * tls_cert_file/tls_key_file present a client certificate. Port 0 then means 802 (1502 without TLS).
 */
struct elk_client_options_t
{
	elk_transport_t	transport;		/**< transport */
	const char*	address;	/**< network transports: IP literal or host name (resolved at connect time); NULL = 127.0.0.1 */
	uint16_t	port;		/**< network transports; 0 = the protocol default: 1502, 802 with TLS, 1883 for MQTT (8883 with TLS) */
	const char*	path;		/**< serial modes: the device, e.g. /dev/ttyUSB0 */
	uint32_t	baud;		/**< serial modes; 0 keeps the device's speed */
	uint32_t	data_bits;	/**< serial modes: 0 = 8, or 7 or 8 (RTU always uses 8) */
	elk_parity_t	parity;		/**< serial modes */
	uint32_t	stop_bits;	/**< serial modes: 0 = 1, or 1 or 2 */
	bool		tls_enabled;	/**< TLS over TCP: ELK_TRANSPORT_TCP and ELK_TRANSPORT_MQTT clients (not an MQTT remote); ELK_ERR_UNSUPPORTED in a build without TLS */
	uint32_t	timeout_ms;	/**< how long to wait for each reply; 0 = 1000 */
	uint32_t	retries;	/**< extra attempts after a timeout; other errors are never retried */
	uint32_t	byte_timeout_ms; /**< stream modes: longest gap between the bytes of one reply, 0 = off */
	const char*	tls_ca_file;	/**< TLS: PEM file of the CA(s) trusted; NULL = the system trust store */
	const char*	tls_cert_file;	/**< TLS: PEM client certificate, or NULL */
	const char*	tls_key_file;	/**< TLS: PEM private key; NULL = the key is in tls_cert_file */
	const char*	tls_server_name; /**< TLS: name to verify and send as SNI; NULL = address */
	bool		tls_insecure;	/**< TLS: trust any server certificate and name (default: verify them) */
	elk_rs485_options_t rs485;	/**< serial modes only (other modes reject anything but `mode` ELK_RS485_OFF): RS-485 direction control */
	bool		retain;		/**< ELK_TRANSPORT_MQTT: set the retain flag of what is published (elk_client_write(), or a remote's device publishes), so the broker holds the last value for a later read */
	const char*	username;	/**< ELK_TRANSPORT_MQTT: user name of the CONNECT, 1 to 127 bytes; NULL = none (plain text on the wire unless tls_enabled) */
	const char*	password;	/**< ELK_TRANSPORT_MQTT: password of the CONNECT, 1 to 127 bytes; needs a user name; NULL = none */
	const char*	client_id;	/**< ELK_TRANSPORT_MQTT: the MQTT client id, 1 to 64 bytes (a broker drops the older connection of a repeated id); NULL = "elk-client" */
};

/**
 * @brief One remote of an elk_options_t: a real PLC the context is the master of.
 *
 * The counterpart of the `(remote ...)` form and of elk_context_add_remote(). Start `options` from a
 * zeroed struct and set the transport and its fields;
 * network transports need an IP literal as address, since a name would be resolved while the
 * endpoints wait.
 */
struct elk_remote_options_t
{
	const char*		name;		/**< 1 to 31 letters, digits, '.', '-' or '_'; unique in the
						     context; copied */
	elk_client_options_t	options;	/**< client settings, as for elk_context_add_remote() */
	uint8_t			unit_id;	/**< unit id of calls that do not name one */
};

/**
 * @brief Creates a Modbus client (master) for one endpoint.
 *
 * A client is independent of every elk_t and endpoint: it only talks to an endpoint over the
 * wire, so it may live in the same process as the endpoint it queries, on another thread. It owns
 * its memory (released by elk_client_close()) and connects lazily on the first call, and again
 * on the first call after a connection error. A client may be used from any thread, but only one
 * thread at a time; use one client per thread to talk in parallel. A host name is resolved at
 * connect time, which blocks for as long as the resolver takes. The library's logging (elk_set_log_sink()) stays process-wide.
 *
 * @param options Settings; strings are copied.
 * @param out Receives the client, or NULL on failure.
 * @return ELK_OK, ELK_ERR_INVALID for invalid options (unknown or endpoint-only mode, a host
 *         that is not an IP address, no port, a bad serial line), ELK_ERR_UNSUPPORTED for TLS or
 *         serial lines on a platform without them, or ELK_ERR_NOMEM. With no client yet to own
 *         the message it is kept per thread, like the one of elk_probe():
 *         elk_last_error(NULL).
 */
ELK_API elk_result_t	elk_client_open(const elk_client_options_t* options,
						   elk_client_t** out);

/**
 * @brief Closes the connection and frees the client.
 * @param client Client to close; NULL is ignored.
 */
ELK_API void		elk_client_close(elk_client_t* client);

/**
 * @brief Message of the most recent failed call on a client.
 *
 * Every failing call overwrites it; a successful call leaves it unchanged. The pointer stays valid
 * until the next failing call on @p client or elk_client_close().
 *
 * @param client Client.
 * @return The message, "" if nothing failed yet.
 */
ELK_API const char*	elk_client_last_error(const elk_client_t* client);

/**
 * @brief Exception code of the most recent ELK_ERR_EXCEPTION on a client.
 *
 * 1 illegal function, 2 illegal data address, 3 illegal data value, 4 endpoint failure, 11 gateway
 * target failed to respond; the endpoint may use others.
 *
 * @param client Client.
 * @return The code, 0 if no call was answered with an exception yet.
 */
ELK_API uint8_t	elk_client_last_exception(const elk_client_t* client);

/**
 * @brief Connects now instead of at the first call.
 *
 * Useful to find out early that the endpoint is not there. A no-op when already connected.
 *
 * @param client Client.
 * @return ELK_OK, ELK_ERR_INVALID (NULL client) or ELK_ERR_IO (refused, unreachable,
 *         serial device missing or busy). The message is in elk_client_last_error().
 */
ELK_API elk_result_t	elk_client_connect(elk_client_t* client);

/**
 * @brief A request for elk_client_request(): what to ask and where the reply goes.
 *
 * Zero the struct, then set the inputs; the exception code of an exception reply is read with
 * elk_client_last_exception().
 */
struct elk_request_t
{
	uint8_t		unit;		/**< in: unit id to ask; 1-255 in the MBAP modes, 1-247 in the RTU and ASCII modes (0 broadcasts there, and only writes make sense) */
	uint8_t		function_code;	/**< in: function code of the request, 1-127 */
	const uint8_t*	data;		/**< in: request data after the function code, may be NULL when data_len is 0 */
	size_t		data_len;	/**< in: bytes of data, at most 252 */
	uint8_t*	reply;		/**< in: receives the reply data after the function code; may be NULL when reply_cap is 0 */
	size_t		reply_cap;	/**< in: size of reply */
	size_t		reply_len;	/**< out: reply data length; set to 0 on failure and for a broadcast */
};

/**
 * @brief Sends any request and returns the reply, for function codes the typed calls do not cover
 *        (including user-defined ones).
 *
 * The request data follows the function code on the wire; the reply data (without the function
 * code) is copied to the request's reply buffer. A reply with the exception bit set is
 * ELK_ERR_EXCEPTION, with elk_client_last_exception() holding the code. In the RTU and ASCII
 * modes unit 0 is the broadcast address: the request is sent, nothing is awaited and reply_len is 0.
 *
 * Every call that takes a @p unit uses it as the endpoint's unit id: 1-255 in the MBAP modes and
 * 1-247 in the RTU and ASCII modes (0 broadcasts there, and only writes make sense).
 *
 * @param client Client.
 * @param request Inputs and reply buffer, see elk_request_t; reply_len is written.
 * @return ELK_OK; ELK_ERR_INVALID for a NULL client or request or an out-of-range value;
 *         ELK_ERR_IO (connect, send or receive failed, or the endpoint closed the connection:
 *         the next call reconnects); ELK_ERR_TIMEOUT; ELK_ERR_EXCEPTION; ELK_ERR_FRAME
 *         (malformed reply, wrong function code, or a reply longer than reply_cap). The
 *         message is in elk_client_last_error().
 */
ELK_API elk_result_t	elk_client_request(elk_client_t* client, elk_request_t* request);

/**
 * @brief Changes bits of a holding register (function code 22): new = (old AND and_mask) OR
 *        (or_mask AND NOT and_mask).
 * @param client Client.
 * @param unit Unit id; 0 broadcasts in the RTU and ASCII modes.
 * @param address Register.
 * @param and_mask Bits to keep.
 * @param or_mask Bits to set where @p and_mask is 0.
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_mask_write_register(elk_client_t* client, uint8_t unit,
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
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_read_write_registers(elk_client_t* client, uint8_t unit,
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
 * @return ELK_OK or an error as for elk_client_request(); ELK_ERR_FRAME for a reply that
 *         does not match the request or the objects that do not fit @p cap.
 */
ELK_API elk_result_t	elk_client_read_device_identification(elk_client_t* client, uint8_t unit,
									 uint8_t read_code, uint8_t object_id,
									 uint8_t* out, size_t cap, size_t* out_len,
									 uint8_t* conformity);

/**
 * @brief Reads the exception status byte (function code 07).
 *
 * @param client Client.
 * @param unit Unit id.
 * @param status Receives the status byte.
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_read_exception_status(elk_client_t* client, uint8_t unit,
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
 * @return ELK_OK or an error as for elk_client_request(); ELK_ERR_FRAME when the
 *         sub-function is not echoed.
 */
ELK_API elk_result_t	elk_client_diagnostics(elk_client_t* client, uint8_t unit,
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
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_get_comm_event_counter(elk_client_t* client, uint8_t unit,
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
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_get_comm_event_log(elk_client_t* client, uint8_t unit,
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
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_report_server_id(elk_client_t* client, uint8_t unit,
							       uint8_t* out, size_t cap, size_t* out_len);

/** @brief One sub-request of elk_client_read_file_records() or elk_client_write_file_records(). */
struct elk_client_file_record_t
{
	uint16_t	file;		/**< file number, 1-65535 */
	uint16_t	record;		/**< first record, 0-9999 */
	uint16_t	length;		/**< number of 16-bit records, at least 1 (record + length - 1 at most 9999) */
	uint16_t*	values;		/**< length values: filled by a read, written by a write */
};

/**
 * @brief Reads file records (function code 14); one reply answers every sub-request.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param records 1-35 sub-requests; each `values` must have room for `length` values and is filled
 *        from the reply.
 * @param count Number of sub-requests.
 * @return ELK_OK or an error as for elk_client_request(); ELK_ERR_FRAME when the reply
 *         does not have the shape of the request.
 */
ELK_API elk_result_t	elk_client_read_file_records(elk_client_t* client, uint8_t unit,
								const elk_client_file_record_t* records,
								size_t count);

/**
 * @brief Writes file records (function code 15); all or nothing.
 *
 * @param client Client.
 * @param unit Unit id.
 * @param records Sub-requests; the byte total of the request (7 + 2 x length each) is at most 251.
 * @param count Number of sub-requests, at least 1.
 * @return ELK_OK or an error as for elk_client_request(); ELK_ERR_FRAME when the reply is
 *         not an echo of the request.
 */
ELK_API elk_result_t	elk_client_write_file_records(elk_client_t* client, uint8_t unit,
								 const elk_client_file_record_t* records,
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
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_read_fifo(elk_client_t* client, uint8_t unit, uint16_t address,
							uint16_t* values, size_t cap, size_t* count);

/**
 * @brief Sends a CANopen general reference request (function code 2B, MEI type 0D).
 *
 * The request is the bytes after the MEI type: control byte, reserved byte 0, optional network id
 * and data type, node, index, subindex, start, count and the data of a write. On success the
 * reply is the bytes after the MEI type (control byte onward, echoing the request).
 *
 * A failure of the CANopen service (`AB FF len 0D AE|CE ...`) is a ELK_ERR_EXCEPTION with
 * elk_client_last_exception() 0xFF; @p reply then holds the bytes after the function code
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
 * @return ELK_OK or an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_canopen_request(elk_client_t* client, uint8_t unit,
							      const uint8_t* request, size_t request_len,
							      uint8_t* reply, size_t cap, size_t* reply_len);

/**
 * @brief Where a value lives on a server and how it is encoded: what elk_client_read() and
 *        elk_client_write() address.
 *
 * It is the part of a point a client needs and nothing of what makes a point simulate (no range,
 * ramp, hooks or limits): the ids (the same elk_id_t as a point and a device) and the
 * encoding of the value. Over the Modbus transports the ELK_PROTOCOL_MODBUS id is the table and the first address;
 * over MQTT the ELK_PROTOCOL_MQTT id is the topic. The transport of the client says which id is used, so the same
 * target works with elk_client_read() and elk_client_write() whatever the protocol. Zero-initialise it
 * and set what you need: a zeroed target has no id, which the calls refuse. Every option is zero by default, so
 * the simple case stays short; `count` and the orders are where a caller gets specific.
 */
struct elk_target_t
{
	elk_id_t		ids[ELK_PROTOCOL_COUNT];	/**< the table and address (ELK_MODBUS_POINT()) or the topic (ELK_MQTT()) of the value */
	elk_id_t		device;		/**< the server's device: ELK_MODBUS_UNIT() is the unit id to ask, 1-255 in the MBAP modes
						     and 1-247 in the RTU and ASCII modes (0 broadcasts there, and only writes make sense).
						     elk_client_read() and elk_client_write() need it over Modbus and ignore it over
						     MQTT; a remote without it uses its own unit id */
	elk_value_type_t	type;		/**< how the value is encoded, as for elk_point_t; for a bit table
						     (ELK_COIL, ELK_DISCRETE) it is ignored and the value is an
						     ELK_TYPE_BOOL; over MQTT it is the type the payload is read
						     as; the ELK_RANGED flag is ignored */
	elk_word_order_t	word_order;	/**< 32- and 64-bit register types only (Modbus) */
	elk_byte_order_t	byte_order;	/**< swaps the bytes of every register (Modbus) */
	uint32_t		length;		/**< ELK_TYPE_STRING: registers, 1 to 123 (Modbus) */
	uint32_t		count;		/**< how many consecutive values: 0 is 1 (Modbus only, never a string). elk_client_read()
						     and elk_client_write() take an array of @c count values; with ELK_TYPE_U16
						     that is a block of raw registers, with ELK_TYPE_BOOL a block of bits. At
						     most 2000 bits or 125 registers a read, 1968 bits or 123 registers a
						     write */
};

/**
 * @brief Reads the value a server currently holds for a target: one exchange.
 *
 * Over the Modbus transports a coil or discrete input is read with function code 01 or 02 and is an
 * ELK_TYPE_BOOL; holding and input registers with 03 or 04, decoded the way elk_registers_to_value()
 * does with the type, orders and length of the target (see the table at elk_point_t). It never waits
 * for the value to change and never polls: it returns what the server holds now.
 *
 * With `target->count` above 1 it reads that many values from consecutive addresses in one exchange
 * and @p out is an array of @c count values: ELK_TYPE_BOOL gives a block of bits, ELK_TYPE_U16 a block of
 * raw registers (the orders still apply), another number type a block of 2- or 4-register values. The
 * calls for the function codes beyond reading and writing values (elk_client_mask_write_register() and
 * the others) stay separate.
 *
 * Over MQTT (a client opened with ELK_TRANSPORT_MQTT) the target is the topic in the MQTT id (1 to 255
 * bytes, no wildcards) and the type the payload is read as, and the read returns the retained message
 * of the topic: it subscribes, takes the retained message the broker sends at once and unsubscribes. A
 * PINGREQ behind the SUBSCRIBE tells at once that none is held, which is ELK_ERR_NO_VALUE; the read
 * never waits for a later publish (see elk_client_subscribe() for every message of a topic over time).
 * The payload is the text the publisher writes: `true` or `false` (also `1` and `0`) for ELK_TYPE_BOOL, a
 * decimal number for the numeric types, the bytes as they are for ELK_TYPE_STRING; one that is not a value
 * of the type is ELK_ERR_FRAME. The connection stays open for the next call; `device` is not used.
 *
 * @param client Client.
 * @param target What to read, and the unit id to ask in `device`.
 * @param out Receives the type and the value, or an array of `target->count` of them; for a string set @c out->text and @c out->text_size first (2 * length + 1 bytes hold any text).
 * @return ELK_OK; ELK_ERR_NO_VALUE when an MQTT topic holds no retained message; ELK_ERR_INVALID for a
 *         NULL argument, a target with no Modbus table (or no MQTT topic), a type that has no register
 *         encoding, a bad string length, an address that runs past 65535 or a text buffer that is too
 *         small; ELK_ERR_FRAME for an MQTT payload that is not a value of the type; otherwise an error as
 *         for elk_client_request() (ELK_ERR_TIMEOUT or ELK_ERR_IO for a broker).
 */
ELK_API elk_result_t	elk_client_read(elk_client_t* client, const elk_target_t* target,
					   elk_value_t* out);

/**
 * @brief Writes a value to a target on a server: one exchange.
 *
 * A coil is written with function code 05 and takes an ELK_TYPE_BOOL value; a holding register or
 * register group with 06 (one register) or 16 (32- and 64-bit numbers, strings), after encoding the
 * value as elk_value_to_registers() does. The value must be of the type of the target: nothing is
 * converted, so there is no silent loss. The discrete and input tables are read-only.
 *
 * Over MQTT the value is published to the topic in the MQTT id (QoS 0, with the retain flag of the options' `retain`) as the text the
 * publisher uses (`true` or `false`, decimal digits, the shortest text that parses back for a float, the
 * text itself), and a PINGREQ behind the PUBLISH checks that the broker took it.
 *
 * @param client Client.
 * @param target Where to write, and the unit id to ask in `device`.
 * @param value What to write; its type is the type of @p target (a bool for a coil). With `target->count`
 *        above 1 an array of @c count values, written in one exchange (function code 15 or 16).
 * @return ELK_OK; ELK_ERR_INVALID for a NULL argument, a target that cannot be written, a value of
 *         another type or text that does not fit; otherwise an error as for elk_client_request().
 */
ELK_API elk_result_t	elk_client_write(elk_client_t* client, const elk_target_t* target,
					    const elk_value_t* value);

/**
 * @brief One message taken from a mailbox: the topic it came on and its value.
 *
 * `value.text` points into this struct (`text`): do not copy the struct and keep using the pointer.
 */
struct elk_message_t
{
	char		topic[256];	/**< the topic the message was published on, as the broker sent it */
	elk_value_t	value;		/**< the payload read as the type of the subscription; a string is in `text` */
	char		text[256];	/**< the bytes of a string payload (and nothing else) */
	uint64_t	time_ms;	/**< when the message arrived, in elk_now_ms() time */
};

/**
 * @brief Creates a mailbox: a queue of received messages that subscriptions of clients feed.
 *
 * Like a mail box, one mailbox takes the messages of many topics and of up to 4 clients, in the order
 * they arrive. It holds 64 messages: when it is full the oldest one is dropped (elk_mailbox_dropped()
 * counts them), so a host that does not keep up sees the latest values. Not thread-safe: use a mailbox
 * and the clients that feed it from one thread at a time.
 *
 * @param out Receives the mailbox, or NULL on failure.
 * @return ELK_OK or ELK_ERR_NOMEM.
 */
ELK_API elk_result_t	elk_mailbox_create(elk_mailbox_t** out);

/** @brief Destroys a mailbox; the clients that fed it forget their subscriptions into it. NULL is allowed. */
ELK_API void		elk_mailbox_destroy(elk_mailbox_t* mailbox);

/**
 * @brief Subscribes a client to a topic: every message of the topic goes into a mailbox, over time.
 *
 * The agnostic way to follow a value that a server pushes (a read returns one value, see
 * elk_client_read(); a subscription is every value, as they come). Over MQTT the MQTT id of the target is the
 * topic filter (`+` and `#` allowed) and `target->type` the type the payloads are read as (as for
 * elk_client_read(); a message that is not a value of the type is dropped and counted). The broker
 * sends the retained message of the filter at once, so it is in the mailbox when this returns. Messages
 * arrive while the host calls elk_mailbox_receive() (or another call of the client). The subscription
 * is made again when the connection was lost and the client connects again. A client holds 8
 * subscriptions. Modbus has no subscriptions: a Modbus client gets ELK_ERR_INVALID.
 *
 * @param client A client opened with ELK_TRANSPORT_MQTT.
 * @param target The topic filter in the MQTT id and the type of the payloads.
 * @param mailbox Where the messages go.
 * @return ELK_OK; ELK_ERR_INVALID for a NULL argument, a client that does not speak MQTT, a bad filter or type, too
 *         many subscriptions, or too many clients feeding @p mailbox; ELK_ERR_IO (also a broker that refused),
 *         ELK_ERR_TIMEOUT or ELK_ERR_FRAME for the broker. The message is in elk_client_last_error().
 */
ELK_API elk_result_t	elk_client_subscribe(elk_client_t* client, const elk_target_t* target,
						elk_mailbox_t* mailbox);

/** @brief Ends a subscription made with the same filter and mailbox; the broker is told when nothing else of the client uses the filter. */
ELK_API elk_result_t	elk_client_unsubscribe(elk_client_t* client, const elk_target_t* target,
						  elk_mailbox_t* mailbox);

/**
 * @brief Takes the oldest message out of a mailbox, waiting for one to arrive when it is empty.
 *
 * The wait reads the clients that feed the mailbox (a lost connection is made again). With timeout 0 it
 * only takes what already arrived.
 *
 * @param mailbox The mailbox.
 * @param timeout_ms How long to wait for a message; 0 does not wait.
 * @param out Receives the message.
 * @return ELK_OK; ELK_ERR_TIMEOUT when none arrived in time; ELK_ERR_INVALID for a NULL argument or a mailbox
 *         that nothing feeds; ELK_ERR_IO or ELK_ERR_FRAME when the connection failed (the text is in
 *         elk_client_last_error() of the client).
 */
ELK_API elk_result_t	elk_mailbox_receive(elk_mailbox_t* mailbox, uint32_t timeout_ms, elk_message_t* out);

/** @brief Messages the mailbox lost: dropped because it was full, or a payload above 256 bytes or not a value of its type. */
ELK_API uint64_t	elk_mailbox_dropped(const elk_mailbox_t* mailbox);

/**
 * @brief Decodes one value from registers, the way a point of that type, word order and byte order is read.
 *
 * A number takes 1 register for U16/S16, 2 for U32/S32/F32 and 4 for U64/S64/F64 (the register layouts
 * are in the table at elk_point_t, for example ABCD is ELK_WORDS_HIGH_FIRST with ELK_BYTES_BIG). The
 * result is exact in the type: a 64-bit integer keeps its 64 bits and a float its bit pattern. A text
 * (ELK_TYPE_STRING) is two ASCII bytes per register, the first byte in the high byte unless the byte
 * order is little, and ends at the first zero byte or after 2 * @p count bytes.
 * It is the code that serves the points, so what a client reads back with the same type and orders
 * is what elk_value_to_registers() wrote. It needs no context and no lock, and keeps no error message.
 *
 * @param regs The registers, in the order they came off the wire (low address first).
 * @param count How many registers @p regs holds: at least the width of the type; for a text, how many hold it (at most 123).
 * @param type The register encoding; not ELK_TYPE_BOOL (a bit, not a register) and without ELK_RANGED.
 * @param word_order Which register of a 32- or 64-bit value comes first; ignored for the other types.
 * @param byte_order ELK_BYTES_LITTLE swaps the two bytes of every register.
 * @param out Receives the type and the value. For a text, @c out->text and @c out->text_size are the buffer to fill (2 * @p count + 1 holds any text) and are left in place.
 * @return ELK_OK, ELK_ERR_INVALID for a NULL argument, a type that has no register encoding, an unknown order or too few registers, or ELK_ERR_NOMEM when a text was cut to fit (what fits is written, terminated).
 */
ELK_API elk_result_t	elk_registers_to_value(const uint16_t* regs, size_t count,
							  elk_value_type_t type, elk_word_order_t word_order,
							  elk_byte_order_t byte_order, elk_value_t* out);

/**
 * @brief Encodes one value into registers, the inverse of elk_registers_to_value().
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
ELK_API elk_result_t	elk_value_to_registers(const elk_value_t* value, elk_word_order_t word_order,
							  elk_byte_order_t byte_order, uint16_t* regs,
							  size_t* count);

#ifdef __cplusplus
}
#endif

#endif
