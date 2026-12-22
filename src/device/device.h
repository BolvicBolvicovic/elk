/**
 * @file
 * @brief Simulated Modbus device: four data tables and the points that own their addresses.
 */
#ifndef DEVICE_H
#define DEVICE_H

#include "vlib/bits.h"
#include "vlib/c_types.h"
#include "vlib/arena.h"
#include "device/behaviour.h"
#include "device/encode.h"
#include "device/fault.h"
#include "device/value.h"
#include <stdbool.h>
#include <stddef.h>

typedef enum space_kind_t space_kind_t;
typedef enum point_kind_t point_kind_t;
typedef enum clock_field_t clock_field_t;
typedef struct point_t point_t;
typedef struct space_t space_t;
typedef struct file_segment_t file_segment_t;
typedef struct device_file_t device_file_t;
typedef struct device_fifo_t device_fifo_t;
typedef struct device_canopen_object_t device_canopen_object_t;
typedef enum function_action_t function_action_t;
typedef struct device_function_t device_function_t;
typedef enum access_protocol_t access_protocol_t;
typedef struct device_access_t device_access_t;
typedef enum access_target_t access_target_t;
typedef enum client_write_t client_write_t;
typedef struct device_t device_t;
typedef enum device_script_kind_t device_script_kind_t;
typedef struct device_script_t device_script_t;
/** @brief Host callback attached to one point: runs when a Modbus client reads or writes it. */
typedef void (*device_point_fn)(void* user, device_t* dev, const device_access_t* access);
/** @brief The API context (include/elk.h), opaque to this layer. */
typedef struct elk_t elk_t;
/**
 * @brief Host callback of a user-defined function code: returns 0 to reply with `reply[0..*reply_size)`
 *        (at most `cap` bytes), 1-255 to answer that exception, DEVICE_FUNCTION_NO_RESPONSE for silence.
 */
typedef int (*device_function_fn_t)(void* user, device_t* dev, u8 unit, u8 code, const u8* data, u32 len, u8* reply, u32 cap, u32* reply_size);

#define DEVICE_NAME_MAX		64
#define DEVICE_MAX_ENDPOINTS	8	/**< endpoints one device can be assigned to */
#define DEVICE_ENDPOINT_NAME_MAX	32	/**< longest endpoint name plus the NUL */
#define DEVICE_ID_OBJECT_MAX	244	/**< 7-byte MEI header + 2-byte object header + value <= MODBUS_MAX_PDU */
/** @brief 253-byte Modbus PDU minus FC, byte count, server ID and run indicator. */
#define DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX	249
#define DEVICE_MAX_EXTENDED_IDS	32
#define DEVICE_MAX_POINTS	8192
#define DEVICE_POINT_NAME_MAX	64	/**< longest point name (63 bytes) plus the NUL */
#define DEVICE_NOTE_MAX		128	/**< longest point note (127 bytes) plus the NUL */
#define DEVICE_UNIT_MAX	16	/**< longest point unit (15 bytes) plus the NUL */
#define DEVICE_MQTT_PREFIX_MAX	128	/**< longest device MQTT topic prefix (127 bytes) plus the NUL */
#define DEVICE_MQTT_TOPIC_MAX	256	/**< longest point MQTT topic (255 bytes) plus the NUL */
#define DEVICE_MQTT_PATH_MAX	(DEVICE_MQTT_PREFIX_MAX + DEVICE_MQTT_TOPIC_MAX)	/**< device_mqtt_path() output plus the NUL */
#define DEVICE_MAX_STRING_REGISTERS	123	/**< a whole string fits one FC 03/04 read */
#define ADDRESS_SPACE_SIZE	65536

/** @brief The four Modbus data tables. */
enum space_kind_t
{
	SPACE_COIL,	/**< read/write bit    (FC 01, 05, 15) */
	SPACE_DISCRETE,	/**< read-only bit     (FC 02)         */
	SPACE_INPUT,	/**< read-only 16 bits (FC 04)         */
	SPACE_HOLDING,	/**< read/write 16 bits(FC 03, 06, 16) */
	/** The point has no Modbus mapping: clients cannot reach it and its words live in the point itself. */
	SPACE_NONE,
	/** Number of Modbus data tables; SPACE_NONE doubles as "no table". */
	SPACE_COUNT = SPACE_NONE,
};

/** @brief How the value of a point is produced. */
enum point_kind_t
{
	POINT_STATIC,	/**< value never changes by itself */
	POINT_RAMP,	/**< value follows a ramp over time */
	POINT_MODEL,	/**< value follows a sine or lag model, or a static value plus noise */
	POINT_MACHINE,	/**< value is driven by a scripted device machine */
	POINT_CLOCK,	/**< value is a field of the wall clock (see clock_field_t) */
};

/** @brief Which wall-clock value a POINT_CLOCK point shows. */
enum clock_field_t
{
	CLOCKF_YEAR,
	CLOCKF_MONTH,
	CLOCKF_DAY,
	CLOCKF_WEEKDAY,	/**< ISO: Monday 1 ... Sunday 7 */
	CLOCKF_HOUR,
	CLOCKF_MINUTE,
	CLOCKF_SECOND,
	CLOCKF_UNIX,	/**< seconds since the epoch, always UTC */
};

/**
 * @brief One configured data point: where it lives, how it is encoded, and how its value
 *        behaves.
 *
 * A point occupies point_width() addresses.
 */
struct point_t
{
	space_kind_t	space;			/**< SPACE_NONE: the point has no Modbus mapping */
	u32		address;		/**< first Modbus address (0 when unmapped) */
	value_type_t	type;
	word_order_t	order;
	byte_order_t	byte_order;		/**< swaps the two bytes of every register */
	point_kind_t	kind;
	point_kind_t	configured_kind;	/**< kind as configured, before client writes */
	bool		pinned;			/**< a host write (device_set_point_at()) claimed the point; device_release_point_at() or a restart undoes it */
	point_kind_t	kind_before_pin;	/**< `kind` when it was pinned: POINT_MACHINE means a machine drives the point too */
	f64		static_value;
	u64		static_raw;		/**< exact VT_U64/VT_S64 static value when static_exact */
	bool		static_exact;
	bool		has_range;		/**< numeric points only: the value stays within range_min..range_max */
	f64		range_min;
	f64		range_max;
	bool		readable;		/**< client reads are served (a mapped point answers Modbus reads; every protocol honours it) */
	bool		read_only;		/**< coil, holding or unmapped only: refused by client writes (host writes allowed) */
	u16		length;			/**< VT_STRING: registers (1..DEVICE_MAX_STRING_REGISTERS) */
	char		padding;		/**< VT_STRING: fills text up to 2*length bytes (0 or ' ') */
	/** Point name as configured (lowercase letters, digits and '-'); device_add_point() copies a NUL-terminated string of at most DEVICE_POINT_NAME_MAX-1 bytes; NULL only for unnamed API-built points. */
	const char*	name;
	/**
	 * VT_STRING: initial text. device_add_point() takes a NUL-terminated string of at most
	 * 2*length bytes and replaces it with its own copy, padded to exactly 2*length bytes.
	 */
	const char*	text;
	ramp_params_t	ramp;
	clock_field_t	clock_field;		/**< POINT_CLOCK */
	bool		clock_utc;		/**< POINT_CLOCK: UTC instead of local time */
	model_t		model;			/**< POINT_MODEL shape; noise modifier of POINT_RAMP */
	/** Human note shown in the register view and web UI. device_add_point() copies a NUL-terminated string of at most DEVICE_NOTE_MAX-1 bytes; NULL means none. */
	const char*	note;
	/** Unit of the value (`degC`, `bar`, `m3/h`). Metadata only: it changes no value or encoding. Numeric points only (not bool, string or clock). device_add_point() copies a NUL-terminated string of at most DEVICE_UNIT_MAX-1 bytes; NULL means none. */
	const char*	unit;
	/** MQTT topic of the point, relative to the device prefix (an MQTT publisher publishes the point there when it changed). device_add_point() copies a NUL-terminated string of at most DEVICE_MQTT_TOPIC_MAX-1 bytes with no `+` or `#` in it; NULL means the point is not published. */
	const char*	mqtt_topic;
	/** SPACE_NONE only: point_width() words holding the point's value in place of a table; allocated by device_add_point(). */
	u16*		words;
	/** @brief Host callback run before a client read serves the point (NULL: none). */
	device_point_fn	on_read;
	void*		on_read_user;
	/** @brief Host callback run after a client write applied to the point (NULL: none). */
	device_point_fn	on_write;
	void*		on_write_user;
};

/**
 * @brief One data table.
 *
 * `owner` is the 1-based index of the point that defines each address (0 = address not
 * defined). Bit spaces store 0 or 1.
 */
struct space_t
{
	u16	value[ADDRESS_SPACE_SIZE];
	u16	owner[ADDRESS_SPACE_SIZE];
};

#define DEVICE_MAX_FILES		16
#define DEVICE_MAX_FILE_SEGMENTS	64
#define DEVICE_MAX_RECORD_VALUES	126
#define DEVICE_MAX_FIFOS		16
#define DEVICE_FUNCTION_NO_RESPONSE	(-1)	/**< device_function_fn_t result: send nothing */
#define DEVICE_MAX_FUNCTIONS		8	/**< user-defined function codes per device */
#define DEVICE_MAX_FUNCTION_CASES		16	/**< (on ...) cases per user-defined code */
#define DEVICE_FUNCTION_PREFIX_MAX	16	/**< request bytes an (on "...") case matches */
#define DEVICE_FUNCTION_REPLY_MAX		252	/**< reply data after the function code */
#define DEVICE_MAX_FIFO_VALUES		31
#define DEVICE_MAX_COM_EVENTS		64
#define DEVICE_MAX_CANOPEN_OBJECTS	64
#define DEVICE_MAX_CANOPEN_OBJECT_BYTES	238

/**
 * @brief One contiguous block of 16-bit register values in a file, starting at Modbus record
 *        number `record`.
 */
struct file_segment_t
{
	u16	record;
	u16	length;
	u16*	values;	/**< length entries, arena-backed */
};

/** @brief Configured FC 20 (Read File Record) storage for one file number. */
struct device_file_t
{
	u16		file_no;
	u32		segment_count;
	file_segment_t	segments[DEVICE_MAX_FILE_SEGMENTS];
};

/**
 * @brief Configured FC 24 (Read FIFO Queue) storage for one FIFO pointer.
 *
 * Values are returned in configured order, non-destructively.
 */
struct device_fifo_t
{
	u16	address;	/**< FIFO pointer address */
	u16	count;		/**< 0..DEVICE_MAX_FIFO_VALUES */
	u16*	values;		/**< count entries, arena-backed */
};

/** @brief One CANopen object served by FC 43 MEI 0x0D SDO transfers. */
struct device_canopen_object_t
{
	u8	node_id;
	u16	index;
	u8	subindex;
	u16	length;
	u8	data[DEVICE_MAX_CANOPEN_OBJECT_BYTES];
};

/**
 * @brief FC 08 diagnostic register bits.
 *
 * The simulator has no UART character stream, so the character-overrun flag/count are always
 * clear; 0x0014 still resets them.
 */
enum diagnostic_register_bit
{
	DIAG_REG_CHARACTER_OVERRUN       = BIT0,
};

/** @brief MEI 14 (Read Device Identification) object ids. */
enum device_id_object
{
	DEVICE_ID_VENDOR_NAME          = 0x00,
	DEVICE_ID_PRODUCT_CODE         = 0x01,
	DEVICE_ID_MAJOR_MINOR_REVISION = 0x02,
	DEVICE_ID_VENDOR_URL           = 0x03,
	DEVICE_ID_PRODUCT_NAME         = 0x04,
	DEVICE_ID_MODEL_NAME           = 0x05,
	DEVICE_ID_USER_APPLICATION_NAME = 0x06,
	DEVICE_ID_STANDARD_COUNT       = 0x07,
};

/** @brief What a user-defined function code answers for one matching request. */
enum function_action_t
{
	FUNCTION_REPLY,		/**< fixed reply data after the function code */
	FUNCTION_ECHO,		/**< the request data, unchanged */
	FUNCTION_EXCEPTION,	/**< exception response with `exception_code` */
	FUNCTION_REGISTERS,	/**< byte count + current values of a table range, like FC 01-04 */
	FUNCTION_NO_RESPONSE,	/**< no response at all */
};

struct action_instance_t; /* defined in device/action.h */

/**
 * @brief One device function: a named entry point a client reaches through a protocol address.
 *
 * Modbus reaches it by a user-defined function code, MQTT by a topic below the device's prefix. A
 * case answers one of the two (`mqtt`) and matches when the request data (Modbus: the bytes after the
 * function code; MQTT: the payload) starts with its prefix; an empty prefix matches every request. A
 * Modbus request no case matches gets exception 03 (illegal data value), an MQTT one gets no reply. A
 * function the host defines has `fn` set and no cases: `fn` answers every request (see
 * device_function_fn_t).
 */
struct device_function_t
{
	u8		modbus_code;		/**< 1-127, not a function code elk implements; 0 = Modbus does not reach it */
	char		mqtt_topic[DEVICE_MQTT_TOPIC_MAX];	/**< topic below the device's prefix; "" = MQTT does not reach it */
	char		name[DEVICE_NAME_MAX];	/**< lowercase letters, digits and '-'; unique on the device */
	u32		case_count;
	device_function_fn_t fn;			/**< host callback (NULL: the cases answer) */
	void*		user;			/**< passed to `fn` */
	/** @brief One `(on ...)` case of a user-defined function code. */
	struct device_function_case_t
	{
		bool		mqtt;		/**< it answers an MQTT call, not a Modbus request */
		u8		prefix[DEVICE_FUNCTION_PREFIX_MAX];
		u8		prefix_len;
		function_action_t	action;
		u8		exception_code;	/**< FUNCTION_EXCEPTION */
		space_kind_t	space;		/**< FUNCTION_REGISTERS */
		u16		address;	/**< FUNCTION_REGISTERS: first address */
		u16		count;		/**< FUNCTION_REGISTERS: registers (or bits) */
		u16		reply_size;	/**< FUNCTION_REPLY */
		u8		reply[DEVICE_FUNCTION_REPLY_MAX];
		struct action_instance_t* script; /**< statements run before the response, or NULL */
	} cases[DEVICE_MAX_FUNCTION_CASES];
};

/** @brief One simulated Modbus device (one unit id). */
struct machine_system_t; /* defined in device/machine.h */
struct action_system_t; /* defined in device/action.h */

/** @brief What a device_access_t touches. */
enum access_target_t
{
	ACCESS_TABLE,		/**< a range of one of the four tables */
	ACCESS_FILE_RECORD,	/**< one FC 14/15 sub-request */
	ACCESS_FIFO,		/**< an FC 18 queue read */
	ACCESS_CANOPEN,		/**< an FC 2B/0D object transfer */
};

/** @brief Which protocol a client access came in on; zero (a Modbus request) is the default. */
enum access_protocol_t
{
	ACCESS_MODBUS,		/**< a Modbus request: `function_code` is its function code */
	ACCESS_MQTT,		/**< an MQTT client write of one point: ACCESS_TABLE of the point's table and address (SPACE_NONE for a point without a Modbus mapping), `function_code` 0 */
};

/** @brief One client access (Modbus, or an MQTT write), handed to a device hook, a point callback or a custom fault handler. */
struct device_access_t
{
	access_protocol_t protocol;	/**< the protocol of the client */
	bool		write;		/**< a write (values set) rather than a read */
	space_kind_t	space;		/**< ACCESS_TABLE only */
	u32		address;	/**< first address; record number; FIFO address; CANopen start offset */
	u32		count;		/**< registers, bits, records or CANopen bytes; 0 for FIFO */
	const u16*	values;		/**< writes: the values about to be stored; reads: NULL */
	u8		function_code;
	access_target_t	target;
	u16		file_no;	/**< ACCESS_FILE_RECORD */
	u8		node_id;	/**< ACCESS_CANOPEN */
	u16		index;		/**< ACCESS_CANOPEN */
	u8		subindex;	/**< ACCESS_CANOPEN */
	const u8*	data;		/**< ACCESS_CANOPEN writes: the bytes about to be stored; reads: NULL */
	u32		data_size;	/**< bytes in `data` */
};

/** @brief What a device_script_t is the text of. */
enum device_script_kind_t
{
	DEVICE_SCRIPT_MACHINE,		/**< a `(machine ...)` form */
	DEVICE_SCRIPT_POINT_ACTION,	/**< the body of an `on-read` or `on-write` of a point */
	DEVICE_SCRIPT_FUNCTION,		/**< the `(on ...)` cases of a function */
	DEVICE_SCRIPT_FAULT,		/**< the `do` (and `else`) statements of a custom fault */
};

/**
 * @brief The config text one script of a device was compiled from.
 *
 * The compiled form cannot be printed again, so the device keeps the text to be described as options
 * (elk_options_t) once more. The strings are in the arena of the device.
 */
struct device_script_t
{
	device_script_kind_t	kind;
	u8			event;	/**< DEVICE_SCRIPT_POINT_ACTION: the action_event_t */
	u8			code;	/**< DEVICE_SCRIPT_FUNCTION: the Modbus function code */
	const char*		name;	/**< a point action's point, a function's or a fault's name; NULL for a machine */
	const char*		text;	/**< the machine form, the action body, the cases or the `do` statements */
	const char*		other;	/**< DEVICE_SCRIPT_FAULT: the `else` statements, or NULL */
};

#define DEVICE_MAX_SCRIPTS	640	/**< machines, point actions, functions and custom faults of one device */

/**
 * @brief One simulated device: its tables, points, faults, machines and counters.
 *
 * The public API addresses a device by its name in the context (`owner`); this struct is internal.
 */
struct device_t
{
	char		name[DEVICE_NAME_MAX];
	char		mqtt_prefix[DEVICE_MQTT_PREFIX_MAX];	/**< topic prefix of the device's MQTT registrations; "" = the device is not published over MQTT */
	u8		unit_id;
	bool		has_unit_id;		/**< the device has a Modbus unit id; false = it has no protocol id and no Modbus endpoint can serve it */
	bool		any_unit;		/**< also answers every unit id no other device has */
	u32		endpoint_count;		/**< names in `endpoints`; 0 = the device lists no endpoint and no endpoint serves it */
	char		endpoints[DEVICE_MAX_ENDPOINTS][DEVICE_ENDPOINT_NAME_MAX];	/**< ids of the endpoints that serve the device */
	elk_t*	owner;			/**< API context that holds the device (set by the API) */
	const struct remote_ops_t* remote_ops;	/**< remotes of the context for point actions and machines, or NULL */
	u8		exception_status;	/**< FC 07 (Read Exception Status) response byte */
	u8		server_id;		/**< FC 17 (Report Server ID) server ID byte */
	u8		run_indicator;		/**< FC 17 Run Indicator Status (0xFF run, 0x00 off) */
	u8		server_id_additional_data[DEVICE_SERVER_ID_ADDITIONAL_DATA_MAX];
	u8		server_id_additional_data_size;
	u16		com_status;		/**< FC 11/12 status: 0 ready, 0xFFFF busy */
	u16		com_event_count;	/**< FC 11/12 event counter, wraps modulo 65536 */
	u16		message_count;		/**< FC 12 + FC 08 bus/slave message count */
	u16		com_event_log_count;	/**< number of configured FC 12 event bytes */
	u8		com_events[DEVICE_MAX_COM_EVENTS]; /**< FC 12 event bytes, in order */
	u16		diagnostic_register;	/**< FC 08 subfunction 0x0002 bitmask */
	u16		diag_comm_error_count;	/**< FC 08 subfunction 0x000C */
	u16		diag_exception_count;	/**< FC 08 subfunction 0x000D */
	u16		diag_no_response_count;	/**< FC 08 subfunction 0x000F */
	u16		diag_nak_count;		/**< FC 08 subfunction 0x0010 */
	u16		diag_busy_count;	/**< FC 08 subfunction 0x0011 */
	u16		diag_overrun_count;	/**< FC 08 subfunction 0x0012 */
	bool		listen_only;		/**< FC 08 subfunction 0x0004 */
	u64		start_ms;		/**< ramps count their time from here */
	s64		wall_fixed_ms;		/**< nonzero pins the wall clock of clock points (tests) */
	s64		wall_ms;		/**< wall clock read by the last tick, restart or add */
	u64		now_ms;			/**< last device_tick, or start_ms before the first tick */
	fault_set_t	faults;
	fault_runtime_t	fault_runtime;
	fault_custom_set_t custom_faults;	/**< user-defined faults, base set only */
	bool		custom_running;		/**< fault_custom_run() is calling handlers: they must not change the table */
	void*		custom_holders;		/**< the API's handler holders, one per installable custom fault */
	arena_t*	arena;			/**< backing arena for dynamic config storage */
	u32		generation;		/**< counts device_reset(): the same pointer with another generation is another device */
	u32		point_count;
	point_t*	points;			/**< DEVICE_MAX_POINTS entries */
	struct name_map* point_names;		/**< name of each named point -> its index in `points` */
	u32		file_count;
	device_file_t*	files;			/**< DEVICE_MAX_FILES entries */
	u32		fifo_count;
	device_fifo_t*	fifos;			/**< DEVICE_MAX_FIFOS entries */
	u32		canopen_object_count;
	device_canopen_object_t* canopen_objects; /**< DEVICE_MAX_CANOPEN_OBJECTS entries */
	u32		script_count;
	device_script_t* scripts;	/**< DEVICE_MAX_SCRIPTS entries, allocated on first use */
	u32		function_count;
	device_function_t* functions;	/**< DEVICE_MAX_FUNCTIONS entries, allocated on first use */
	char		device_id[DEVICE_ID_STANDARD_COUNT][DEVICE_ID_OBJECT_MAX + 1];
	/** @brief One extended Read Device Identification object. */
	struct
	{
		u8	id;
		char	value[DEVICE_ID_OBJECT_MAX + 1];
	}		extended_id[DEVICE_MAX_EXTENDED_IDS];
	u32		extended_id_count;
	space_t		spaces[SPACE_COUNT];
	struct machine_system_t* machines; /**< up to MACHINE_MAX_MACHINES, arena-backed */
	struct action_system_t* actions; /**< point actions (on-read/on-write), arena-backed, NULL when none */
	u32		point_hooks;	/**< points carrying an on_read or on_write callback */
	/** @brief Host hook run on Modbus client reads/writes (NULL: none); returns 0 or an exception code. */
	u8		(*access_fn)(void* user, device_t* dev, const device_access_t* access);
	void*		access_user;
	/** @brief Host hook run after a Modbus client write was applied (NULL: none); the access carries the stored values. */
	void		(*written_fn)(void* user, device_t* dev, const device_access_t* access);
	void*		written_user;
	bool		gateway;		/**< every request is forwarded to the remote `gateway_remote`; the device has no points, machines or function codes */
	u8		gateway_remote;		/**< index of the remote in the context */
	u8		gateway_unit;		/**< unit id sent upstream; 0 = the unit of the request */
	u8		request_unit;		/**< unit id of the request being handled, set by net_handle_pdu() */
};

/**
 * @brief Creates an empty device in the arena.
 *
 * Returns NULL if the arena is out of memory.
 */
/**
 * @brief Bytes device_new() and @p points configured points (with their names, notes and topics)
 *        take in an arena, so a caller can size the arena before it builds anything.
 */
u32		device_arena_bytes(u32 points);

device_t*	device_new(arena_t* arena, u64 start_ms);

/**
 * @brief Makes @p dev what device_new() returns, keeping the memory it already has.
 *
 * Its points, tables, machines and actions are cleared and every field starts over, so a removed
 * device can serve as a new one. The strings that its points copied into the arena stay there.
 */
void		device_reset(device_t* dev, u64 start_ms);

/**
 * @brief Installs a custom fault on the device (replaces the one of the same name, appends
 *        otherwise) and resolves a point target to the point's width.
 * @return false if the fault is invalid (see fault_custom_check()), the point target does not
 *         start a configured point, or the table is full.
 */
bool		device_install_custom_fault(device_t* dev, const fault_custom_t* fault);

/** @brief Removes a custom fault by name; false if the device has none of that name. */
bool		device_remove_custom_fault(device_t* dev, const char* name);

/**
 * @brief Assigns the device to the endpoint named `id`.
 *
 * Returns NULL on success (also when already assigned), or a static error message.
 */
const char*	device_add_endpoint(device_t* dev, const char* id);

/** @brief Drops the assignment to the endpoint named `id`; false if the device was not assigned to it. */
bool		device_remove_endpoint(device_t* dev, const char* id);

/** @brief True if the device is assigned to the endpoint named `id` by an (endpoints ...) form or elk_device_add_endpoint(). */
bool		device_bound_to(const device_t* dev, const char* id);

/** @brief Says whether the endpoint named @p id counts, for the checks of unit ids (an endpoint that does not address devices by unit id does not). */
typedef bool (*device_endpoint_fn)(void* user, const char* id);

/**
 * @brief True if some endpoint is listed by both devices, so their unit ids must differ.
 *
 * @p counts (NULL = every endpoint counts) lets a caller leave out the endpoints that do not use unit ids.
 */
bool		device_shares_endpoint(const device_t* a, const device_t* b, device_endpoint_fn counts, void* user);

/** @brief The first of `devices[0..count)`, other than `dev`, that has the unit id of `dev` and shares an endpoint with it (see device_shares_endpoint()); NULL if none. */
device_t*	device_find_unit_conflict(device_t* const* devices, u32 count, const device_t* dev, device_endpoint_fn counts,
					  void* user);

/** @brief The first of `devices[0..count)`, other than `dev`, that answers every unit id and shares an endpoint with it (see device_shares_endpoint()); NULL if none. */
device_t*	device_find_any_unit_clash(device_t* const* devices, u32 count, const device_t* dev, device_endpoint_fn counts,
					   void* user);

/**
 * @brief Adds a point.
 *
 * Returns NULL on success, or a static error message.
 */
const char*	device_add_point(device_t* dev, const point_t* point);

/**
 * @brief Removes the point named `name`; the points after it keep their order and move down one index.
 *
 * Refused (static message) for an unknown name, a point a machine drives, a device that has machines or
 * point actions (they name points by address and would be left pointing at nothing), and a point that
 * another point's model or lag follows. The name, text and other strings stay in the arena, unused. Bumps
 * `generation`, so watches built on the old indices start over.
 */
const char*	device_remove_point(device_t* dev, const char* name);

/** @brief True when @p topic is a valid MQTT topic of a point: 1 to DEVICE_MQTT_TOPIC_MAX-1 bytes and no `+` or `#` (a publish may not carry wildcards). */
bool		device_mqtt_topic_ok(const char* topic);

/** @brief True when @p prefix is a valid device MQTT topic prefix: at most DEVICE_MQTT_PREFIX_MAX-1 bytes and no `+` or `#`. */
bool		device_mqtt_prefix_ok(const char* prefix);

/**
 * @brief Joins a device prefix and a point topic the way a publisher does: leading `/` of each
 *        part dropped, empty parts skipped, one `/` between them. Returns the length.
 *
 * Two points publish at the same topic exactly when their paths are equal (`"/t"` and `"t"`,
 * prefixes `"/a"` and `"a"`, or `"a/b"` + `"c"` and `"a"` + `"b/c"`). Also used by the publisher
 * to put the broker root in front (@p prefix the root, @p topic a path).
 */
u32		device_mqtt_path(const char* prefix, const char* topic, char out[DEVICE_MQTT_PATH_MAX]);

/**
 * @brief Finds a published point of @p devices whose path (device_mqtt_path() of its device's
 *        prefix and its topic) is @p path, skipping device @p skip (may be NULL). Devices without
 *        a prefix publish nothing and are skipped. Returns the device (and the point in @p index),
 *        or NULL.
 */
const device_t*	device_mqtt_find(device_t* const* devices, u32 count, const char* path,
				 const device_t* skip, u32* index);

/**
 * @brief Finds a device of @p devices (not @p dev itself) that publishes at the path of one of the
 *        points of @p dev under @p prefix. Returns it, with the point of @p dev in @p point and
 *        the other device's in @p other_point, or NULL. An empty @p prefix publishes nothing.
 */
const device_t*	device_find_mqtt_clash(device_t* const* devices, u32 count, const device_t* dev,
				       const char* prefix, u32* point, u32* other_point);

/** @brief Index of the first point from index @p first on that is a lag whose target is no point of @p dev, or DEVICE_MAX_POINTS. */
u32		device_find_lag_without_target(const device_t* dev, u32 first);

/** @brief Index of the first point of @p dev with an mqtt topic when the device has no mqtt prefix, or DEVICE_MAX_POINTS. */
u32		device_find_topic_without_prefix(const device_t* dev);

/** @brief Registers (or bits) the point occupies: value_width(type), or `length` for a string. */
u32		point_width(const point_t* point);

/**
 * @brief Keeps the config text of a script the device compiled, copying the strings into its arena.
 *
 * A note with the same kind, event and name replaces the earlier one. Returns NULL, or a static
 * error message.
 */
const char*	device_script_note(device_t* dev, device_script_kind_t kind, u8 event, u8 code, const char* name,
				   const char* text, const char* other);

/** @brief The note of the script of that kind, event and name, or NULL. */
const device_script_t*	device_script_find(const device_t* dev, device_script_kind_t kind, u8 event, const char* name);

/** @brief Index of the point whose first address is `address`, or DEVICE_MAX_POINTS. */
u32		device_find_point(const device_t* dev, space_kind_t space, u32 address);

/** @brief Index of the point named @p name (mapped or not), or DEVICE_MAX_POINTS. */
u32		device_find_point_named(const device_t* dev, const char* name);

/** @brief Reads the decoded value of point @p index, mapped or not; fails on strings. */
bool		device_get_point_at(const device_t* dev, u32 index, val_t* out);

/** @brief device_set_point() for point @p index, mapped or not: the point becomes host-owned. */
bool		device_set_point_at(device_t* dev, u32 index, const val_t* in);

/**
 * @brief Undoes device_set_point_at() on point @p index: the point goes back to the kind it had
 *        (a machine keeps driving what it drove), at `now_ms`.
 *
 * Fails when the point is not pinned.
 */
bool		device_release_point_at(device_t* dev, u32 index, u64 now_ms);

/**
 * @brief Moves every ramp to its value at `now_ms`.
 *
 * Call before serving a read.
 */
void		device_tick(device_t* dev, u64 now_ms);

/**
 * @brief Starts every model from scratch at `now_ms`: lag from its initial value (or goal), stuck
 *        values released.
 *
 * Call once the whole device is built, because a lag may follow a point declared after it.
 * device_restart() calls it too.
 */
void		device_reset_models(device_t* dev, u64 now_ms);

/** @brief device_reset_models() for the points from index `first` on; earlier models keep running. */
void		device_reset_models_from(device_t* dev, u32 first, u64 now_ms);

/**
 * @brief True when a read of [address, address+count) covers a point whose degradation has
 *        failed it, at the device time of the last device_tick().
 *
 * Read handlers answer exception 04 for it. The point's configured `fail-after-ms` applies
 * whatever its current kind: a client write or a host claim removes the model effects but not
 * the failure; restart heals it. Writes are not checked.
 */
bool		device_range_failed(const device_t* dev, space_kind_t space, u32 address, u32 count);

/** @brief True for points whose value changes with time: ramps, models and clocks. */
bool		point_is_timed(const point_t* point);

/**
 * @brief Restarts the device at `now_ms`: restores every point to its configured kind and
 *        initial value, restarts ramp timelines, resets machine runtimes (initial state, vars, timers
 *        and on-enter), and re-arms fault schedules from `now_ms` except for the restart kind, which
 *        keeps its progress.
 *
 * Protocol counters, files, FIFOs, the RNG seed and configured data stay unchanged.
 */
void		device_restart(device_t* dev, u64 now_ms);

/**
 * @brief Reads `qty` consecutive addresses.
 *
 * Fails if any address is out of range or undefined.
 */
bool		device_read(const device_t* dev, space_kind_t space, u32 address, u32 qty, u16* out);

/** @brief True when every point owning an address of the range is readable (client reads). */
bool		device_range_readable(const device_t* dev, space_kind_t space, u32 address, u32 qty);

/**
 * @brief device_read() as a Modbus client: also fails if any point in the range is not readable.
 *
 * Host-side reads (the C API, the HTTP control API, the register view) use device_read() and
 * see every defined address.
 */
bool		device_client_read(const device_t* dev, space_kind_t space, u32 address, u32 qty, u16* out);

/**
 * @brief Writes `qty` consecutive addresses.
 *
 * Fails (and writes nothing) if any address is out of range, undefined or machine-owned. A
 * written ramp point becomes static. On success, runs any matching machine on-write handlers
 * in the same request.
 */
bool		device_write(device_t* dev, space_kind_t space, u32 address, u32 qty, const u16* in);

/** @brief True when no address in the range belongs to a read-only or machine-driven point (client writes). */
bool		device_range_writable(const device_t* dev, space_kind_t space, u32 address, u32 qty);

/**
 * @brief device_write() as a Modbus client: also fails if any point in the range is read-only.
 *
 * Host-side writes (the C API, the HTTP control API) use device_write() and may write them.
 */
bool		device_client_write(device_t* dev, space_kind_t space, u32 address, u32 qty, const u16* in);

/**
 * @brief True when writing @p in to the range leaves every ranged point in it within its limits.
 *
 * The check is on the value the point would hold afterwards, so a write that covers only some of a
 * 32- or 64-bit point's registers is judged on those registers plus the others as they are. Read-only
 * and machine-driven points, which a write refuses for another reason, are skipped. Used by the
 * Modbus write functions and by the host-facing writes (C API, HTTP); machines, point actions and
 * the model do not call it.
 */
bool		device_write_in_limits(const device_t* dev, space_kind_t space, u32 address, u32 qty, const u16* in);

/** @brief True when @p value is within the range of point @p index, or the point has none. */
bool		device_value_in_limits(const device_t* dev, u32 index, f64 value);

/**
 * @brief Reads/writes one decoded point value.
 *
 * Machine-driven points use these instead of raw register access. Both fail on strings.
 */
bool		device_get_point(const device_t* dev, space_kind_t space, u32 address, val_t* out);
bool		device_set_point(device_t* dev, space_kind_t space, u32 address, const val_t* in);

/**
 * @brief Writes one decoded value to point @p index as a client of any protocol would: what a Modbus
 *        client write refuses is refused here.
 *
 * Fails (and changes nothing) for a string point, one that refuses client writes, one driven by a machine, one in
 * the discrete or input table, a value outside the point's range, and a value of the wrong kind
 * (bool for a bit point, number otherwise). A mapped or unmapped point is written alike (an unmapped
 * one in its own words). The point becomes static and the machine on-write handlers of a mapped
 * point run; hooks and actions are the caller's, as for a Modbus write.
 */
bool		device_client_write_point(device_t* dev, u32 index, const val_t* in);

/** @brief Why a client write of one point is refused (device_client_write_check()). */
enum client_write_t
{
	CLIENT_WRITE_OK,		/**< the write would be applied */
	CLIENT_WRITE_NOT_WRITABLE,	/**< the point refuses client writes (access read-only or private), is in a read-only table, or no point */
	CLIENT_WRITE_MACHINE,		/**< a machine drives the point */
	CLIENT_WRITE_OUT_OF_RANGE,	/**< the value is outside the point's range */
	CLIENT_WRITE_INVALID,		/**< a string where a number is, a number where a string is, or the wrong kind of value */
};

/**
 * @brief What device_client_write_point() (or device_client_write_text() for a string, with @p in NULL
 *        and @p text_len the length) would do with point @p index, without doing it.
 */
client_write_t	device_client_write_check(const device_t* dev, u32 index, const val_t* in, u32 text_len);

/**
 * @brief device_client_write_point() for a string point: @p len bytes of @p text, padded up to the point's
 *        2 * length bytes with its padding character. Fails when the text is longer.
 */
bool		device_client_write_text(device_t* dev, u32 index, const char* text, u32 len);

/**
 * @brief device_set_point() with host-write semantics, used by point actions.
 *
 * The point becomes POINT_STATIC like after a client write (a machine-driven point stays
 * machine-driven) and no hook, machine on-write handler or action runs.
 */
bool		device_set_point_host(device_t* dev, space_kind_t space, u32 address,
				      const val_t* in);

/**
 * @brief Reads a string point as text, up to its first NUL byte.
 *
 * Fails if no string point starts at `address` or `size` is smaller than the text plus its NUL.
 */
bool		device_get_string(const device_t* dev, space_kind_t space, u32 address, char* out,
				  size_t size);

/**
 * @brief Replaces a string point's registers with `text`, NUL padded; clients may still write it.
 *
 * Fails if no string point starts at `address` or the text is longer than 2*length bytes.
 */
bool		device_set_string(device_t* dev, space_kind_t space, u32 address, const char* text);

/**
 * @brief Adds `length` consecutive file-record register values starting at `record` in file
 *        `file_no`.
 *
 * Values are copied into the device arena. Returns NULL on success, or a static error message.
 */
const char*	device_add_file_record(device_t* dev, u16 file_no, u16 record, u16 length,
				       const u16* values);

/**
 * @brief Removes the file record range of `file_no` that starts at `record`; the file goes with its
 *        last range. The values stay in the arena (unused). NULL on success, or a static error message.
 */
const char*	device_remove_file_record(device_t* dev, u16 file_no, u16 record);

/**
 * @brief Reads `length` consecutive file-record registers starting at `record` in `file_no`.
 *
 * Fails if the file or any requested record is not defined.
 */
bool		device_read_file_records(const device_t* dev, u16 file_no, u16 record, u16 length,
					 u16* out);

/**
 * @brief True if `length` consecutive file-record registers starting at `record` in `file_no`
 *        are defined and writable.
 */
bool		device_can_write_file_records(const device_t* dev, u16 file_no, u16 record,
					      u16 length);

/**
 * @brief Writes `length` consecutive file-record registers starting at `record` in `file_no`.
 *
 * Fails if the file or any requested record is not defined.
 */
bool		device_write_file_records(device_t* dev, u16 file_no, u16 record, u16 length,
					  const u16* in);

/**
 * @brief Adds a function (copied).
 *
 * The caller checks that the code is not one elk implements. Returns NULL on success, or a
 * static error message (duplicate code or name, too many functions, out of memory).
 */
const char*	device_add_function(device_t* dev, const device_function_t* fc);

/** @brief Removes the function named `name`; the later ones keep their order. NULL on success, or a static error message. */
const char*	device_remove_function(device_t* dev, const char* name);

/** @brief The function whose Modbus function code is `code`, or NULL; NULL for code 0. */
const device_function_t* device_find_function(const device_t* dev, u8 code);

/**
 * @brief Adds a FIFO queue identified by `address` with `count` register values.
 *
 * Values are copied into the device arena and returned in order by FC 24. Returns NULL on
 * success, or a static error message.
 */
const char*	device_add_fifo(device_t* dev, u16 address, u16 count, const u16* values);

/** @brief Removes the FIFO queue at `address`. NULL on success, or a static error message. */
const char*	device_remove_fifo(device_t* dev, u16 address);

/**
 * @brief Reads a configured FIFO queue identified by `address`.
 *
 * On success sets `*count` (0..DEVICE_MAX_FIFO_VALUES) and copies values into `out`. Fails if
 * the FIFO is not defined.
 */
bool		device_read_fifo(const device_t* dev, u16 address, u16* count, u16* out);

/**
 * @brief Replaces the contents of the FIFO queue at `address` with `count` values.
 *
 * Fails if the FIFO is not defined or `count` is above DEVICE_MAX_FIFO_VALUES.
 */
bool		device_set_fifo(device_t* dev, u16 address, u16 count, const u16* values);

/**
 * @brief Adds a CANopen object.
 *
 * Returns NULL on success, or a static error message. Node ids are 1..127, length is
 * 1..DEVICE_MAX_CANOPEN_OBJECT_BYTES, and each (node, index, subindex) triple may be
 * configured only once per device.
 */
const char*	device_add_canopen_object(device_t* dev, u8 node_id, u16 index, u8 subindex,
					  u16 length, const u8* data);

/** @brief Removes the CANopen object (node, index, subindex). NULL on success, or a static error message. */
const char*	device_remove_canopen_object(device_t* dev, u8 node_id, u16 index, u8 subindex);

/**
 * @brief Sets a standard identification object, or adds an extended one (id 128-255) in id order.
 *
 * The failure text is a predicate the caller prefixes with the object it names.
 */
const char*	device_add_id_object(device_t* dev, u8 id, const char* value);

/** @brief Finds a configured CANopen object, or NULL if there is none. */
const device_canopen_object_t* device_find_canopen_object(const device_t* dev, u8 node_id,
							   u16 index, u8 subindex);

/**
 * @brief Reads/writes `count` bytes at `offset` in a configured object.
 *
 * Fails if the object is absent or the range is outside its stored data. All configured
 * objects are writable.
 */
bool		device_canopen_read(const device_t* dev, u8 node_id, u16 index, u8 subindex,
				    u16 offset, u16 count, u8* out);
bool		device_canopen_write(device_t* dev, u8 node_id, u16 index, u8 subindex,
				     u16 offset, u16 count, const u8* in);

/** @brief True for SPACE_COIL and SPACE_DISCRETE. */
bool		space_is_bit(space_kind_t space);

const char*	space_name(space_kind_t space);

#endif
