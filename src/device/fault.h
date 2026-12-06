/**
 * @file
 * @brief Fault definitions, schedules and per-request fault decisions.
 */
#ifndef FAULT_H
#define FAULT_H

#include "vlib/c_types.h"
#include "util/rng.h"
#include <stdbool.h>

typedef enum fault_kind_t fault_kind_t;
typedef enum fault_corrupt_mode_t fault_corrupt_mode_t;
typedef struct fault_schedule_step_t fault_schedule_step_t;
typedef struct fault_t fault_t;
typedef struct fault_decision_t fault_decision_t;
typedef struct fault_set_t fault_set_t;
typedef struct fault_schedule_state_t fault_schedule_state_t;
typedef struct fault_runtime_t fault_runtime_t;
typedef struct fault_custom_state_t fault_custom_state_t;
typedef enum fault_target_kind_t fault_target_kind_t;
typedef struct fault_target_t fault_target_t;
typedef struct fault_request_t fault_request_t;
typedef struct fault_custom_t fault_custom_t;
typedef struct fault_custom_set_t fault_custom_set_t;
typedef struct mogbus_device_t device_t;

#define FAULT_MAX_SCHEDULE_STEPS 8

/**
 * @brief One independently configurable fault on a device.
 *
 * - FAULT_DELAY             : the response is sent `delay_ms` late
 * - FAULT_DROP              : the response is never sent
 * - FAULT_EXCEPTION         : the response is replaced by an exception PDU
 * - FAULT_CORRUPT           : the response is corrupted as `corrupt_mode` says
 * - FAULT_DISCONNECT        : the response is dropped and the connection is closed
 * - FAULT_RESTART           : the device restarts after the request is processed
 * - FAULT_SENSOR_DISCONNECT : the device reports its sensors as disconnected
 * Keep the existing order: kinds are appended so fault bits and the RNG draw
 * order of already configured faults stay stable.
 */
enum fault_kind_t {
	FAULT_DELAY,
	FAULT_DROP,
	FAULT_EXCEPTION,
	FAULT_CORRUPT,
	FAULT_DISCONNECT,
	FAULT_RESTART,
	FAULT_SENSOR_DISCONNECT,
	FAULT_KIND_COUNT,
};

/** @brief Accepted ranges of fault parameters, shared by the config loader and runtime control. */
enum
{
	FAULT_MIN_DELAY_MS	= 1,
	FAULT_MAX_DELAY_MS	= 60000,
	FAULT_MIN_EXCEPTION	= 1,
	FAULT_MAX_EXCEPTION	= 11,	/**< standard codes 01-08, 0A, 0B; 09 is reserved */
	FAULT_MAX_CUSTOM	= 4,	/**< custom faults per device */
	FAULT_MAX_FCS		= 8,	/**< function codes a custom fault can filter on */
	FAULT_CUSTOM_NAME_MAX	= 32,	/**< including the terminating NUL */
	FAULT_MIN_EVERY		= 2,
	FAULT_MAX_EVERY		= 65535,
};

#define FAULT_BIT(kind) ((u8)(1u << (kind)))
_Static_assert(FAULT_KIND_COUNT <= 8, "fault mask no longer fits in u8");

/**
 * @brief How a fired FAULT_CORRUPT damages the response.
 *
 * - FAULT_CORRUPT_NONE     : not corrupting; in a fault_t it means FAULT_CORRUPT_PDU
 * - FAULT_CORRUPT_PDU      : flip one byte of the response PDU
 * - FAULT_CORRUPT_REGISTER : flip one register value before it is encoded
 * - FAULT_CORRUPT_CHECKSUM : damage the transport checksum
 */
enum fault_corrupt_mode_t {
	FAULT_CORRUPT_NONE = 0,
	FAULT_CORRUPT_PDU,
	FAULT_CORRUPT_REGISTER,
	FAULT_CORRUPT_CHECKSUM,
	FAULT_CORRUPT_MODE_COUNT,
};

/**
 * @brief One step of a deterministic request schedule.
 *
 * A step fires for exactly `count` consecutive requests after waiting `after_ms`.
 */
struct fault_schedule_step_t
{
	u32	after_ms;
	u32	count;
};

/** @brief Configuration of one fault kind: parameters, percent or schedule. */
struct fault_t
{
	u32			delay_ms;
	u8			exception_code;	/**< standard Modbus exception code, nonzero */
	u32			percent;	/**< chance per request, 0..100 */
	fault_corrupt_mode_t	corrupt_mode;	/**< used only by FAULT_CORRUPT */
	u8			schedule_count;	/**< 0..FAULT_MAX_SCHEDULE_STEPS */
	u64			schedule_id;	/**< 0 = no schedule */
	u32			source;		/**< 0 = device base, else machine/state overlay; set by device_effective_faults */
	u64			origin_ms;	/**< overlay activation time, the schedule origin when source != 0 */
	fault_schedule_step_t	schedule[FAULT_MAX_SCHEDULE_STEPS];
};

/**
 * @brief What the server must do with one response.
 *
 * A nonzero exception_code replaces the response; corrupt selects the damage. restart and
 * sensor_disconnect are actions and do not drop the response.
 */
struct fault_decision_t
{
	bool			drop;
	bool			disconnect;
	bool			restart;
	bool			sensor_disconnect;
	u32			delay_ms;
	u8			exception_code;
	fault_corrupt_mode_t	corrupt;
	u8			custom_fired;	/**< bit i: custom fault i fired (it ran before processing) */
};

/** @brief The faults configured on a device, at most one per kind. */
struct fault_set_t
{
	u8		present;
	fault_t		by_kind[FAULT_KIND_COUNT];
};

/**
 * @brief Progress through one kind's schedule across requests.
 *
 * `step` is the next step to start and equals schedule_count when the schedule has finished.
 */
struct fault_schedule_state_t
{
	u64	schedule_id;	/**< schedule the progress below belongs to */
	u32	source;		/**< fault source and activation time the progress belongs to */
	u64	origin_ms;
	u16	step;
	u32	remaining;	/**< requests left in the active step */
	u64	next_at_ms;	/**< earliest start time for `step` */
};

/** @brief Trigger progress of one custom fault: matching requests seen and schedule progress. */
struct fault_custom_state_t
{
	u32			seen;	/**< matching requests so far, for `every` */
	fault_schedule_state_t	schedule;
};

/** @brief Schedule progress of every fault kind and custom fault of a device. */
struct fault_runtime_t
{
	fault_schedule_state_t	by_kind[FAULT_KIND_COUNT];
	fault_custom_state_t	custom[FAULT_MAX_CUSTOM];
};

/**
 * @brief What a custom fault acts on.
 *
 * - FAULT_TARGET_DEVICE : the whole device; the fault's own filters choose requests
 * - FAULT_TARGET_POINT  : one configured point; only requests touching it match
 */
enum fault_target_kind_t {
	FAULT_TARGET_DEVICE,
	FAULT_TARGET_POINT,
	FAULT_TARGET_COUNT,
};

/**
 * @brief The target of a custom fault.
 *
 * For FAULT_TARGET_POINT, `space` (a space_kind_t) and `address` name the point's first address;
 * `width` (addresses the point occupies) is filled in by device_install_custom_fault().
 */
struct fault_target_t
{
	fault_target_kind_t	kind;
	u8			space;
	u32			address;
	u32			width;
};

/**
 * @brief The part of a request PDU a custom fault looks at.
 *
 * `has_range` is false for requests without a table range (diagnostics, identification, file
 * records, FIFO, user function codes). Otherwise the request touches `count` addresses from
 * `address` in `space` (a space_kind_t); FC 23 also writes `count2` addresses from `address2`
 * in the same table (`count2` is 0 for every other function code).
 */
struct fault_request_t
{
	u8	fc;
	bool	has_range;
	u8	space;
	u32	address;
	u32	count;
	u32	address2;
	u32	count2;
};

/**
 * @brief Internal custom fault handler, called before the request is processed with the
 *        context lock held.
 *
 * `fired` tells whether the trigger fired for this matching request; the handler runs for every
 * matching request so it can undo what it did. Returns false when it failed (logged; the
 * request is served anyway).
 */
typedef bool (*fault_custom_fn)(void* user, device_t* dev, const fault_target_t* target,
				const fault_request_t* request, bool fired);

/**
 * @brief A user-defined fault: a named trigger, request filters, a target and a handler.
 *
 * Trigger, exactly one style: percent (default 100), a schedule (schedule_id != 0, same
 * semantics as the built-in kinds) or `every` N with `fire` K (of each N matching requests
 * the first K fire). Filters: function codes (fc_count 0 = all) and, for a device target, an
 * inclusive address range. Requests that do not match never roll, advance a counter or call
 * the handler. Start from fault_custom_defaults() and check with fault_custom_check().
 */
struct fault_custom_t
{
	char			name[FAULT_CUSTOM_NAME_MAX];
	u32			percent;	/**< 0..100, used when neither every nor a schedule is set */
	u32			every;		/**< 0 = off, else FAULT_MIN_EVERY..FAULT_MAX_EVERY */
	u32			fire;		/**< 1..every-1: how many of each `every` requests fire */
	u8			schedule_count;	/**< 0 = no schedule */
	u64			schedule_id;	/**< set by the install from schedule_count/schedule; do not fill in */
	fault_schedule_step_t	schedule[FAULT_MAX_SCHEDULE_STEPS];
	u8			fc_count;
	u8			fcs[FAULT_MAX_FCS];
	bool			address_filter;
	u16			address_first;
	u16			address_last;
	fault_target_t		target;
	fault_custom_fn		fn;		/**< required */
	void*			user;		/**< handed back to `fn` untouched */
};

/** @brief The custom faults of a device in install order (machine overlays never carry any). */
struct fault_custom_set_t
{
	u8		count;
	fault_custom_t	faults[FAULT_MAX_CUSTOM];
};

/**
 * @brief Rolls each configured fault independently and combines the decisions for one
 *        response.
 *
 * `runtime` carries per-kind schedule progress across requests; `start_ms` is the schedule
 * origin (device start or last restart) of base faults; an overlay fault (source != 0) uses
 * its own origin_ms instead. A fault with a nonzero schedule_id fires by schedule instead of
 * percent: the first step starts at the origin + after_ms, each step fires for count
 * consecutive requests, and each later step starts after_ms after the request that completed
 * the previous one. Changing schedule_id, source or origin_ms, or removing the kind from the
 * active set, resets that kind's progress. An empty set never drops, delays or disconnects. A
 * fired corrupt fault with FAULT_CORRUPT_NONE in the set still reports FAULT_CORRUPT_PDU.
 *
 * Custom faults are not decided here: fault_custom_run() runs them before the request is processed.
 */
fault_decision_t	fault_decide_at(const fault_set_t* set, rng_t* rng,
					fault_runtime_t* runtime, u64 now_ms, u64 start_ms);

/** @brief Fault kind names as written in configs and URLs, indexed by fault_kind_t. */
extern const char* const FAULT_KIND_NAMES[FAULT_KIND_COUNT];

/** @brief Corrupt mode names as written in configs, indexed by the mode; FAULT_CORRUPT_NONE is NULL. */
extern const char* const FAULT_CORRUPT_MODE_NAMES[FAULT_CORRUPT_MODE_COUNT];

/** @brief Name of a fault kind as written in configs and URLs, e.g. "sensor-disconnect"; "" when out of range. */
const char*	fault_kind_name(fault_kind_t kind);

/** @brief Name of a corrupt mode ("pdu", "register", "checksum"); NONE reads as "pdu". */
const char*	fault_corrupt_mode_name(fault_corrupt_mode_t mode);

/**
 * @brief Checks a fault the way the config loader does, for faults set at runtime.
 *
 * Parameter ranges, the reserved exception code 9, and the transport rules: checksum
 * corruption needs a transport with a checksum (`mbap` false) and disconnect needs a
 * connection (`tcp_like`).
 * @return NULL if valid, else a static message.
 */
const char*	fault_check(fault_kind_t kind, const fault_t* fault, bool tcp_like, bool mbap);

/**
 * @brief The stable, nonzero schedule_id of the schedule steps in `fault` (FNV-1a over count and steps).
 *
 * Set `schedule_count` and `schedule` first; the runtime notices a changed definition by its id.
 */
u64		fault_schedule_hash(const fault_t* fault);

/**
 * @brief Installs `fault` as the fault of its kind, replacing any earlier one, and restarts that
 *        kind's schedule progress.
 *
 * The caller checks the fault with fault_check() first.
 */
void		fault_set_install(fault_set_t* set, fault_runtime_t* runtime, fault_kind_t kind,
				  const fault_t* fault);

/**
 * @brief Removes the fault of a kind and its schedule progress.
 * @return false if the kind was not set.
 */
bool		fault_set_remove(fault_set_t* set, fault_runtime_t* runtime, fault_kind_t kind);

/** @brief Target kind names ("device", "point"), indexed by fault_target_kind_t. */
extern const char* const FAULT_TARGET_KIND_NAMES[FAULT_TARGET_COUNT];

/** @brief Name of a target kind; "" when out of range. */
const char*	fault_target_kind_name(fault_target_kind_t kind);

/** @brief A custom fault with the default trigger (percent 100, fire 1), a device target, no filters and no handler. */
static inline fault_custom_t
fault_custom_defaults(void)
{
	fault_custom_t fault = { 0 };

	fault.percent     = 100;
	fault.fire        = 1;
	fault.target.kind = FAULT_TARGET_DEVICE;
	return fault;
}

/**
 * @brief Checks a custom fault: name, exactly one trigger, ranges, filters, target and handler.
 *
 * Whether a point target exists is checked by device_install_custom_fault().
 * @return NULL if valid, else a static message.
 */
const char*	fault_custom_check(const fault_custom_t* fault);

/**
 * @brief Describes a request PDU for the custom fault filters (table and address range).
 *
 * `req_len` 0 gives fc 0 and no range.
 */
fault_request_t	fault_request_describe(const u8* req, u32 req_len);

/**
 * @brief True when the request passes the function code filter and the target.
 *
 * A device target also applies the address filter and matches requests without a range only
 * when there is no address filter; a point target needs a request on the point's table whose
 * addresses overlap the point's.
 */
bool		fault_custom_matches(const fault_custom_t* fault, const fault_request_t* request);

/**
 * @brief Installs a custom fault, replacing the one of the same name or appending, and
 *        restarts its trigger progress.
 *
 * The caller checks the fault with fault_custom_check() first.
 * @return false if the table is full.
 */
bool		fault_set_install_custom(fault_custom_set_t* set, fault_runtime_t* runtime,
					 const fault_custom_t* fault);

/**
 * @brief Removes the custom fault of that name and its trigger progress.
 * @return false if there is none.
 */
bool		fault_set_remove_custom(fault_custom_set_t* set, fault_runtime_t* runtime, const char* name);

/**
 * @brief Decides every custom fault of `dev` for one request, in install order, and calls the
 *        handler of each matching one (fired or not).
 *
 * Runs before the request is processed. The caller skips broadcasts, listen-only devices and
 * gateway devices. A matching fault rolls percent, counts `every` or steps its schedule; a
 * fault that does not match changes nothing. A fired call is logged at debug level (ok or
 * failed). A handler must not install or remove custom faults.
 * @return bit i set when fault i fired (also when its handler failed).
 */
u8		fault_custom_run(device_t* dev, rng_t* rng, u64 now_ms, const u8* req, u32 req_len);

#endif
