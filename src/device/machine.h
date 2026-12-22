/**
 * @file
 * @brief Machine runtime definitions filled by the config compiler.
 */
#ifndef MACHINE_H
#define MACHINE_H

#include "device/device.h"
#include "device/expr.h"
#include "util/rng.h"
#include <stdbool.h>

typedef enum machine_role_t machine_role_t;
typedef enum machine_stmt_kind_t machine_stmt_kind_t;
typedef enum machine_target_kind_t machine_target_kind_t;
typedef enum machine_target_status_t machine_target_status_t;
typedef struct machine_target_result_t machine_target_result_t;
typedef enum machine_after_kind_t machine_after_kind_t;
typedef struct machine_var_def_t machine_var_def_t;
typedef struct machine_stmt_t machine_stmt_t;
typedef struct machine_write_handler_t machine_write_handler_t;
typedef struct machine_state_def_t machine_state_def_t;
typedef struct machine_transition_def_t machine_transition_def_t;
typedef struct machine_def_t machine_def_t;
typedef struct machine_system_t machine_system_t;

#define MACHINE_MAX_MACHINES      8
#define MACHINE_MAX_STATES        16
#define MACHINE_MAX_TRANSITIONS   32
#define MACHINE_MAX_VARS          16
#define MACHINE_MAX_STATEMENTS    128
#define MACHINE_MAX_EXPR_NODES    512
#define MACHINE_MAX_FIRINGS       64
#define MACHINE_MAX_WRITE_HANDLERS 16
#define MACHINE_EVAL_BUDGET       1000
#define MACHINE_NAME_MAX          64
#define MACHINE_TOPIC_MAX         128	/**< bytes of a topic of remote-read and remote-write, the NUL included */

/** @brief Kinds of statement lists a machine owns. */
enum machine_role_t
{
	MACHINE_ROLE_ENTER, MACHINE_ROLE_TICK, MACHINE_ROLE_EXIT,
	MACHINE_ROLE_WHEN, MACHINE_ROLE_WRITE, MACHINE_ROLE_COUNT,
};

/**
 * @brief Machine runtime descriptions.
 *
 * T4 fills these while reading the config; the runtime deep-copies them into the device arena
 * and never touches s7.
 */
enum machine_stmt_kind_t
{
	STMT_SET, STMT_WHEN, STMT_UNLESS,
	STMT_REMOTE_WRITE,	/**< queue a write to a remote: the remote point is remote_*, the value expr_root */
	STMT_REMOTE_READ,	/**< queue a read of a remote point; the reply goes to the `into` target (target_kind, var_index or space/address) */
};

/** @brief What a machine statement assigns to. */
enum machine_target_kind_t
{
	TARGET_VAR, TARGET_POINT,
};

/** @brief Outcome of resolving the target of a machine statement. */
enum machine_target_status_t
{
	MACHINE_TARGET_OK,
	MACHINE_TARGET_NOT_FOUND,
	MACHINE_TARGET_RAMP,
	MACHINE_TARGET_CONFLICT,
	MACHINE_TARGET_STRING,
	MACHINE_TARGET_STATUS_COUNT,
};

/** @brief A resolved statement target with the status of the lookup. */
struct machine_target_result_t
{
	u32			index;
	machine_target_status_t	status;
};

/** @brief How the delay of a timed transition is given. */
enum machine_after_kind_t
{
	AFTER_NONE, AFTER_LITERAL, AFTER_RANDOM,
};

/** @brief A machine variable with its name and initial value. */
struct machine_var_def_t
{
	char	name[MACHINE_NAME_MAX];
	val_t	initial;
};

/** @brief One compiled machine statement. */
struct machine_stmt_t
{
	machine_stmt_kind_t kind;
	u16	expr_root;		/**< STMT_SET: value expr; STMT_WHEN/UNLESS: condition */
	machine_target_kind_t target_kind; /**< STMT_SET only */
	u16	var_index;		/**< TARGET_VAR */
	u8	space;			/**< TARGET_POINT: numeric space_kind_t value */
	u32	address;		/**< TARGET_POINT */
	u16	first_child;		/**< STMT_WHEN/UNLESS: first child statement */
	u16	child_count;		/**< number of child statements */
	u8	remote;			/**< STMT_REMOTE_*: remote index of the context */
	u8	remote_unit;		/**< STMT_REMOTE_*: unit id; 0 = the remote's default */
	u8	remote_space;		/**< STMT_REMOTE_*: numeric space_kind_t value of the remote point */
	u32	remote_address;		/**< STMT_REMOTE_* */
	char	remote_topic[MACHINE_TOPIC_MAX];	/**< STMT_REMOTE_* of an MQTT remote: the topic; `remote_space` then only says bit (coil) or number (holding) */
};

/** @brief Statements a machine runs when a client writes a watched point. */
struct machine_write_handler_t
{
	u16	first, count;	/**< statements run on a successful client write */
	u8	space;		/**< configured point to watch */
	u32	address;
};

/** @brief A machine state: its name and the statements of its handlers. */
struct machine_state_def_t
{
	char	name[MACHINE_NAME_MAX];
	u16	on_enter_first, on_enter_count;
	u16	on_tick_first,  on_tick_count;
	u16	on_exit_first,  on_exit_count;
	fault_set_t faults;	/**< active-state overlay on the device faults */
};

/** @brief A transition between two machine states with its optional condition. */
struct machine_transition_def_t
{
	u16	from, to;
	bool	has_when;
	u16	when_root;
	machine_after_kind_t after_kind;
	u64	after_literal_ms;
	u64	after_min_ms, after_max_ms;
};

/** @brief A state machine definition: states, transitions, variables and statements. */
struct machine_def_t
{
	char	name[MACHINE_NAME_MAX];
	u16	initial_state;
	bool	has_state_register;
	u8	state_register_space;
	u32	state_register_address;
	u16	var_count;
	machine_var_def_t vars[MACHINE_MAX_VARS];
	u16	state_count;
	machine_state_def_t states[MACHINE_MAX_STATES];
	u16	write_handler_count;
	machine_write_handler_t write_handlers[MACHINE_MAX_WRITE_HANDLERS];
	u16	transition_count;
	machine_transition_def_t transitions[MACHINE_MAX_TRANSITIONS];
	u16	statement_count;
	machine_stmt_t statements[MACHINE_MAX_STATEMENTS];
	u16	node_count;
	expr_node_t nodes[MACHINE_MAX_EXPR_NODES];
};

/** @brief Machine runtime of one device (declared in device.h; fields private to the runtime). */
struct machine_system_t
{
	machine_def_t	defs[MACHINE_MAX_MACHINES];
	u16		count;
	bool		finalized;
	u64		seed;			/**< raw server seed, mixed with unit id on finalize */
	rng_t		rng;

	u16		current[MACHINE_MAX_MACHINES];
	u64		entered_at[MACHINE_MAX_MACHINES];
	u64		advanced_to[MACHINE_MAX_MACHINES];
	val_t		vars[MACHINE_MAX_MACHINES][MACHINE_MAX_VARS];
	u64		deadline[MACHINE_MAX_MACHINES][MACHINE_MAX_TRANSITIONS];
	/** [machine][state][role] bitmask of failure kinds already warned about. */
	u8		warned[MACHINE_MAX_MACHINES][MACHINE_MAX_STATES][MACHINE_ROLE_COUNT];
	bool		cap_warned[MACHINE_MAX_MACHINES];
};

/**
 * @brief Runs `count` statements starting at `first`, recursing into when/unless bodies.
 *
 * Shared by machines and point actions. Variables live in ctx->vars. Returns false on the first
 * failure with ctx->failure set (a failed point write is EXPR_FAIL_POINT). With `host_writes`
 * a set! of a point freezes it like a client write instead of claiming it for a machine.
 */
bool		machine_exec_statements(device_t* dev, const machine_stmt_t* statements,
					const expr_node_t* nodes, u16 first, u16 count,
					expr_ctx_t* ctx, bool host_writes, u16 depth);

/**
 * @brief Checks one set! point target, rejecting ramps and points already claimed by another
 *        machine.
 *
 * On success, records `machine_id` as the point's owner.
 */
machine_target_result_t machine_check_target_point(const device_t* dev, space_kind_t space,
						   u32 address, u8* owners, u8 machine_id);

/**
 * @brief Ensures `dev` has machine storage, allocating it on first use.
 *
 * Returns NULL on success or a static error text.
 */
const char*	device_machines_prepare(device_t* dev);

/**
 * @brief Adds a machine copy to `dev`.
 *
 * Returns NULL on success or a static error text.
 */
const char*	device_add_machine(device_t* dev, const machine_def_t* def);

/** @brief Validates and initializes all added machines at dev->start_ms. */
const char*	device_finalize_machines(device_t* dev);

/**
 * @brief Call before finalize.
 *
 * Mixes `server_seed` with the device unit id.
 */
void		device_seed_machines(device_t* dev, u64 server_seed);

/**
 * @brief Advances every machine in declaration order.
 *
 * Called by device_tick.
 */
void		device_machines_advance(device_t* dev, u64 now_ms);

/**
 * @brief Resets every machine to its initial state, vars and timers at `now_ms` and runs the
 *        initial on-enter handler.
 *
 * Does nothing before finalization.
 */
void		device_machines_restart(device_t* dev, u64 now_ms);

/**
 * @brief Runs on-write handlers whose point overlaps [address, address + qty) after a
 *        successful client write.
 *
 * Does not fire transitions.
 */
void		device_machines_on_write(device_t* dev, space_kind_t space, u32 address,
					 u32 qty, u64 now_ms);

/**
 * @brief Device faults overridden by the active state of each machine, in declaration order
 *        (the earliest machine wins for each kind).
 */
fault_set_t	device_effective_faults(const device_t* dev);

/** @brief True if any machine state configures `kind`, even if that state is inactive. */
bool		device_machine_fault_present(const device_t* dev, fault_kind_t kind);

/**
 * @brief True if any machine state overlay configures FAULT_CORRUPT with `mode`, even if that
 *        state is inactive.
 *
 * A corrupt overlay with FAULT_CORRUPT_NONE counts as FAULT_CORRUPT_PDU.
 */
bool		device_machine_corrupt_mode_present(const device_t* dev,
						    fault_corrupt_mode_t mode);

#endif
