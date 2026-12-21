/**
 * @file
 * @brief Compiles (machine ...) forms into the machine runtime tables.
 */
#include "util/mqtt_wire.h"
#include "config/config_machine.h"
#include "config/config_fault.h"
#include "device/action.h"
#include "util/log.h"
#include "vlib/macros.h"
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

typedef struct point_ref_t point_ref_t;
typedef struct machine_state_t machine_state_t;
typedef struct staged_stmt_t staged_stmt_t;
typedef struct top_list_t top_list_t;
typedef struct compile_t compile_t;
typedef struct action_def_t action_def_t;
typedef struct action_pending_t action_pending_t;
typedef struct fault_pending_t fault_pending_t;
typedef struct function_pending_t function_pending_t;
typedef enum operand_rule_t operand_rule_t;
typedef enum result_rule_t result_rule_t;
typedef struct expr_form_t expr_form_t;

/** @brief Kinds of statement handlers a machine state can have. */
enum
{
	HANDLER_ENTER,
	HANDLER_TICK,
	HANDLER_EXIT,
	HANDLER_WRITE,
	HANDLER_COUNT,
};

/** @brief Handler forms as the config spells them, indexed by HANDLER_*. */
static const char* const HANDLER_NAMES[HANDLER_COUNT] = {
	[HANDLER_ENTER] = "on-enter",
	[HANDLER_TICK]  = "on-tick",
	[HANDLER_EXIT]  = "on-exit",
	[HANDLER_WRITE] = "on-write",
};

/** @brief Value types as the error messages name them. */
static const char* const VAL_TYPE_NAMES[] = { [VAL_BOOL] = "boolean", [VAL_NUM] = "number" };

#define MACHINE_POINT_REF_MAX \
	(MACHINE_MAX_MACHINES * (MACHINE_MAX_STATEMENTS + MACHINE_MAX_EXPR_NODES + \
				 MACHINE_MAX_WRITE_HANDLERS + 1))
#define ACTION_MAX_DEFS 64
#define EMITTED_NONE UINT16_MAX
#define NO_CHILD_SLOT UINT16_MAX

/** @brief A point referenced by a machine statement or expression, resolved after parsing. */
struct point_ref_t
{
	u16		machine_index;
	u16		state_index;
	u16		expr_index;	/**< EMITTED_NONE for set! targets */
	space_kind_t	space;
	u32		address;
	const char*	text;		/**< copy of the s7 form in the scratch arena */
};

/** @brief A top-level (define-action ...): its name and the items after it. */
struct action_def_t
{
	char		name[MACHINE_NAME_MAX];
	s7_pointer	body;	/**< params, vars and statements */
};

/** @brief An (on-read ...)/(on-write ...) body of the current device, compiled at its end. */
struct action_pending_t
{
	space_kind_t	space;
	u32		address;
	const char*	name;	/**< point name, or NULL for a point a program built */
	action_event_t	event;
	s7_pointer	body;	/**< the items after on-read/on-write */
	s7_pointer	at;	/**< the whole (on-read ...) form, for error lines */
};

/** @brief A (fault (kind custom) ...) of the current device, compiled at its end. */
struct fault_pending_t
{
	fault_custom_t	fault;		/**< everything but the handler */
	s7_pointer	run;		/**< the statements after `do` */
	s7_pointer	other;		/**< the statements after `else`, or NULL */
	s7_pointer	at;		/**< the (fault ...) form, for error lines */
};

/** @brief The statements of one (on ...) case of a (function ...) of the current device, compiled at its end. */
struct function_pending_t
{
	u8		code;		/**< Modbus function code of the function */
	u8		case_index;
	u32		count;		/**< statements at the start of `body` */
	s7_pointer	body;		/**< the statements, followed by the response form */
	s7_pointer	at;		/**< the (on ...) case, for error lines */
};

/** @brief Parser state lives in the scratch arena, never in a device or machine_def_t. */
struct machine_state_t
{
	point_ref_t	point_refs[MACHINE_POINT_REF_MAX];
	u32		point_ref_count;
	u16		ref_by_stmt[MACHINE_MAX_MACHINES][MACHINE_MAX_STATEMENTS];
	u16		state_register_ref[MACHINE_MAX_MACHINES];
	u16		write_ref[MACHINE_MAX_MACHINES][MACHINE_MAX_WRITE_HANDLERS];
	action_def_t	action_defs[ACTION_MAX_DEFS];	/**< kept for the whole file */
	u16		action_def_count;
	action_pending_t action_pending[ACTION_MAX_INSTANCES];	/**< bodies of the current device */
	u16		action_pending_count;
	fault_pending_t	fault_pending[FAULT_MAX_CUSTOM];
	u8		fault_pending_count;
	function_pending_t function_pending[DEVICE_MAX_FUNCTIONS * DEVICE_MAX_FUNCTION_CASES];
	u16		function_pending_count;
};

/** @brief A parsed statement waiting for its children before it is emitted in order. */
struct staged_stmt_t
{
	machine_stmt_t	stmt;
	s7_pointer	form;
	u16		first_child_staged;
	u16		next_sibling;
	u16		state_index;
	u8		handler;
	bool		top;
	u16		ref_index;	/**< point_refs index + 1, for set! on a point */
};

/** @brief Indices of the top-level statements of one handler. */
struct top_list_t
{
	u16	indices[MACHINE_MAX_STATEMENTS];
	u16	count;
};

/** @brief Working state while compiling the statements of one machine state. */
struct compile_t
{
	form_ctx_t*	ctx;
	machine_state_t* state;
	machine_def_t*	def;
	u16		machine_index;
	u16		state_index;
	u8		handler;
	const char*	machine_name;
	const char*	state_name;
	staged_stmt_t	staged[MACHINE_MAX_STATEMENTS];
	u32		staged_count;
	top_list_t	tops[MACHINE_MAX_STATES][HANDLER_COUNT];
	top_list_t	write_tops[MACHINE_MAX_WRITE_HANDLERS];
	u16		emitted[MACHINE_MAX_STATEMENTS];
	/** Point actions only: the device whose points the body reads, and the attached point. */
	device_t*	action_dev;
	space_kind_t	self_space;
	u32		self_address;
	bool		no_self;	/**< custom fault on the device: `self` names nothing */
	u16		param_count;	/**< the first variables are read-only parameters */
	const char*	owner;		/**< error prefix replacing the machine/state one */
};

#define EXPR_ARITY_ANY UINT8_MAX

/** @brief Which operand types an expression form accepts. */
enum operand_rule_t
{
	OPERAND_NONE,
	OPERAND_NUMBERS,
	OPERAND_SAME_TYPE,
	OPERAND_BOOLEANS,
};

/** @brief How the result type of an expression form is derived. */
enum result_rule_t
{
	RESULT_NUM,
	RESULT_BOOL,
	RESULT_BRANCHES,	/**< IF: type of the compiled branches */
};

/** @brief Compiles one expression form into expression nodes. */
typedef bool (*expr_compile_fn)(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);

/** @brief One expression form of the machine language: name, arity and typing rules. */
struct expr_form_t
{
	const char*	name;
	expr_kind_t	kind;
	expr_compile_fn	compile;
	operand_rule_t	operands;
	result_rule_t	result;
	space_kind_t	space;		/**< SPACE_COUNT for non-point forms */
	u8		min_len;
	u8		max_len;	/**< EXPR_ARITY_ANY for variadic forms */
};

static bool compile_point(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_nullary(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_binary(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_logical(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_unary(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_not(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_if(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);
static bool compile_remote_state(compile_t*, s7_pointer, const expr_form_t*, val_type_t*, u16*);

/**
 * @brief Lengths are s7 list lengths including the head; point forms validate their own
 *        address form.
 */
static const expr_form_t EXPR_FORMS[] = {
	{ "coil",      EXPR_POINT,      compile_point,   OPERAND_NONE, RESULT_BOOL, SPACE_COIL,     2, 2 },
	{ "discrete",  EXPR_POINT,      compile_point,   OPERAND_NONE, RESULT_BOOL, SPACE_DISCRETE, 2, 2 },
	{ "input",     EXPR_POINT,      compile_point,   OPERAND_NONE, RESULT_NUM,  SPACE_INPUT,    2, 2 },
	{ "holding",   EXPR_POINT,      compile_point,   OPERAND_NONE, RESULT_NUM,  SPACE_HOLDING,  2, 2 },
	{ "now-ms",    EXPR_NOW_MS,     compile_nullary, OPERAND_NONE, RESULT_NUM,  SPACE_COUNT,    1, 1 },
	{ "elapsed-ms", EXPR_ELAPSED_MS, compile_nullary, OPERAND_NONE, RESULT_NUM, SPACE_COUNT,    1, 1 },
	{ "remote-ok?", EXPR_REMOTE_OK, compile_remote_state, OPERAND_NONE, RESULT_BOOL, SPACE_COUNT, 2, 2 },
	{ "remote-age-ms", EXPR_REMOTE_AGE_MS, compile_remote_state, OPERAND_NONE, RESULT_NUM, SPACE_COUNT, 2, 2 },
	{ "+",         EXPR_ADD,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "-",         EXPR_SUB,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "*",         EXPR_MUL,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "/",         EXPR_DIV,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "min",       EXPR_MIN,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "max",       EXPR_MAX,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "mod",       EXPR_MOD,        compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "abs",       EXPR_ABS,        compile_unary,   OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 2, 2 },
	{ "floor",     EXPR_FLOOR,      compile_unary,   OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 2, 2 },
	{ "round",     EXPR_ROUND,      compile_unary,   OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 2, 2 },
	{ "truncate",  EXPR_TRUNCATE,   compile_unary,   OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 2, 2 },
	{ "bit-and",   EXPR_BIT_AND,    compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "bit-or",    EXPR_BIT_OR,     compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "bit-xor",   EXPR_BIT_XOR,    compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "shift",     EXPR_SHIFT,      compile_binary,  OPERAND_NUMBERS,   RESULT_NUM,  SPACE_COUNT, 3, 3 },
	{ "bit-set?",  EXPR_BIT_SET,    compile_binary,  OPERAND_NUMBERS,   RESULT_BOOL, SPACE_COUNT, 3, 3 },
	{ "<",         EXPR_LT,         compile_binary,  OPERAND_NUMBERS,   RESULT_BOOL, SPACE_COUNT, 3, 3 },
	{ "<=",        EXPR_LE,         compile_binary,  OPERAND_NUMBERS,   RESULT_BOOL, SPACE_COUNT, 3, 3 },
	{ ">",         EXPR_GT,         compile_binary,  OPERAND_NUMBERS,   RESULT_BOOL, SPACE_COUNT, 3, 3 },
	{ ">=",        EXPR_GE,         compile_binary,  OPERAND_NUMBERS,   RESULT_BOOL, SPACE_COUNT, 3, 3 },
	{ "=",         EXPR_EQ,         compile_binary,  OPERAND_SAME_TYPE, RESULT_BOOL, SPACE_COUNT, 3, 3 },
	{ "and",       EXPR_AND,        compile_logical, OPERAND_BOOLEANS, RESULT_BOOL, SPACE_COUNT, 3, EXPR_ARITY_ANY },
	{ "or",        EXPR_OR,         compile_logical, OPERAND_BOOLEANS, RESULT_BOOL, SPACE_COUNT, 3, EXPR_ARITY_ANY },
	{ "not",       EXPR_NOT,        compile_not,     OPERAND_BOOLEANS, RESULT_BOOL, SPACE_COUNT, 2, 2 },
	/* IF's operand rule applies to its condition; branches only need matching types. */
	{ "if",        EXPR_IF,         compile_if,      OPERAND_BOOLEANS, RESULT_BRANCHES, SPACE_COUNT, 4, 4 },
};

static inline const expr_form_t*
find_expr_form(const char* head)
{
	for (u32 i = 0; i < ARRAY_COUNT(EXPR_FORMS); i++)
	{
		if (strcmp(head, EXPR_FORMS[i].name) == 0)
			return &EXPR_FORMS[i];
	}
	return NULL;
}

static bool
name_ok(const char* name)
{
	if (!name ||
	    name[0] == '\0' ||
	    strlen(name) >= MACHINE_NAME_MAX)
		return false;
	if (name[0] < 'a' || name[0] > 'z')
		return false;
	for (const char* p = name; *p; p++)
	{
		if ((*p >= 'a' && *p <= 'z') ||
		    (*p >= '0' && *p <= '9') ||
		    *p == '-')
			continue;
		return false;
	}
	return true;
}

static const char*
copy_form_text(form_ctx_t* ctx, s7_pointer form)
{
	FORM_SCOPE(ctx, form);
	return form_full_text(ctx, form);
}

static bool
fail_at(compile_t* c, s7_pointer form, const char* fmt, ...)
	__attribute__((format(printf, 3, 4)));

static bool
fail_at(compile_t* c, s7_pointer form, const char* fmt, ...)
{
	char	detail[240];
	va_list	ap;

	va_start(ap, fmt);
	vsnprintf(detail, sizeof(detail), fmt, ap);
	va_end(ap);
	if (c->owner)
		return form_fail_at(c->ctx, form, "%s: %s: %s", c->owner, form_text(c->ctx, form), detail);
	return form_fail_at(c->ctx, form, "machine '%s', state '%s', %s: %s",
			 c->machine_name ? c->machine_name : "(unknown)",
			 c->state_name ? c->state_name : "(none)",
			 form_text(c->ctx, form), detail);
}

static inline bool
fail_machine(compile_t* c, const char* form, const char* reason)
{
	return form_fail(c->ctx, "machine '%s', %s: %s",
			 c->machine_name ? c->machine_name : "(unknown)", form, reason);
}

static machine_state_t*
get_machine_state(form_ctx_t* ctx)
{
	machine_state_t* state = NULL;

	if (ctx->machine_state)
		return ctx->machine_state;
	if (!ctx->scratch)
	{
		form_fail(ctx, "config has no scratch arena for machine forms");
		return NULL;
	}
	state = ARENA_PUSH_ARRAY_ALIGNED(ctx->scratch, machine_state_t, 1, 8);
	if (!state)
	{
		form_fail(ctx, "out of memory while reading machine forms");
		return NULL;
	}
	ctx->machine_state = state;
	return state;
}

static inline bool
is_head(s7_pointer form, const char* head)
{
	const char* found = form_head_name(form);

	return found && strcmp(found, head) == 0;
}

static bool
parse_literal(form_ctx_t* ctx, s7_pointer form, val_t* out)
{
	FORM_SCOPE(ctx, form);
	if (s7_is_boolean(form))
	{
		*out = (val_t){ .type = VAL_BOOL, .b = s7_boolean(ctx->sc, form) };
		return true;
	}
	if (s7_is_integer(form) || s7_is_real(form))
	{
		f64 number = s7_is_integer(form) ? (f64)s7_integer(form) : (f64)s7_real(form);

		if (!isfinite(number))
			return false;
		*out = (val_t){ .type = VAL_NUM, .n = number };
		return true;
	}
	return false;
}

static inline u16
find_var(const machine_def_t* def, const char* name)
{
	for (u16 i = 0; i < def->var_count; i++)
	{
		if (strcmp(def->vars[i].name, name) == 0)
			return i;
	}
	return MACHINE_MAX_VARS;
}

static inline u16
find_state(const machine_def_t* def, const char* name)
{
	for (u16 i = 0; i < def->state_count; i++)
	{
		if (strcmp(def->states[i].name, name) == 0)
			return i;
	}
	return MACHINE_MAX_STATES;
}

static inline bool
add_node(compile_t* c, s7_pointer form, expr_node_t node, u16* out)
{
	if (c->def->node_count >= MACHINE_MAX_EXPR_NODES)
		return fail_at(c, form, "MACHINE_MAX_EXPR_NODES exceeded");
	*out = c->def->node_count++;
	c->def->nodes[*out] = node;
	return true;
}

static bool
add_point_ref(compile_t* c, s7_pointer form, space_kind_t space, u32 address,
	      u16 expr_index, u16* out)
{
	const char* text = NULL;

	if (c->state->point_ref_count >= MACHINE_POINT_REF_MAX)
		return fail_at(c, form, "too many machine point references");
	text = copy_form_text(c->ctx, form);
	if (!text)
		return false;
	*out = ++c->state->point_ref_count;
	c->state->point_refs[*out - 1] = (point_ref_t){
		.machine_index = c->machine_index,
		.state_index = c->state_index,
		.expr_index = expr_index,
		.space = space,
		.address = address,
		.text = text,
	};
	return true;
}

static bool
parse_point_form(compile_t* c, s7_pointer form, space_kind_t* space, u32* address)
{
	const char* head = form_head_name(form);
	const expr_form_t* spec = NULL;
	s7_pointer	addr = NULL;
	s64		value = 0;

	*space = SPACE_COUNT;
	if (!head)
		return fail_at(c, form, "expected a point like (holding 0)");
	spec = find_expr_form(head);
	if (!spec || spec->space == SPACE_COUNT)
		return fail_at(c, form, "unknown point space");
	*space = spec->space;
	if (s7_list_length(c->ctx->sc, form) != 2 ||
	    !s7_is_integer(s7_cadr(form)))
		return fail_at(c, form, "expected a whole-number point address");

	addr  = s7_cadr(form);
	value = (s64)s7_integer(addr);
	if (value < 0 || value > 65535)
		return fail_at(c, form, "point address must be between 0 and 65535");
	*address = (u32)value;
	return true;
}

static inline bool
statement_form(s7_pointer form)
{
	const char* head = form_head_name(form);

	return head && (strcmp(head, "set!") == 0 || strcmp(head, "when") == 0 ||
			strcmp(head, "unless") == 0 || strcmp(head, "remote-write") == 0 ||
			strcmp(head, "remote-read") == 0);
}

static bool compile_expr(compile_t* c, s7_pointer form, val_type_t* type, u16* root);
static bool compile_stmt(compile_t* c, s7_pointer form, bool top);

static inline val_type_t
form_type(const expr_form_t* spec, val_type_t branch_type)
{
	switch (spec->result)
	{
	case RESULT_NUM:      { return VAL_NUM; } break;
	case RESULT_BOOL:     { return VAL_BOOL; } break;
	case RESULT_BRANCHES: { return branch_type; } break;
	default:              { INVALID_CODE_PATH; } break;
	}
}

static inline bool
boolean_operand_ok(const expr_form_t* spec, val_type_t type)
{
	return spec->operands != OPERAND_BOOLEANS || type == VAL_BOOL;
}

/** @brief Point actions resolve points while compiling: configured and not a string. */
static bool
action_point_ok(compile_t* c, s7_pointer form, space_kind_t space, u32 address, const char* what)
{
	u32 index = device_find_point(c->action_dev, space, address);

	if (index == DEVICE_MAX_POINTS)
		return fail_at(c, form, "%s must name the first address of a configured point", what);
	if (c->action_dev->points[index].type == VT_STRING)
		return fail_at(c, form, "a string point has no number to read or write");
	return true;
}

static bool
compile_point(compile_t* c, s7_pointer form, const expr_form_t* spec,
	      val_type_t* type, u16* root)
{
	space_kind_t	space = SPACE_COUNT;
	u32		address = 0;
	u16		ref = 0;
	expr_node_t	node = { 0 };

	if (!parse_point_form(c, form, &space, &address))
		return false;
	if (c->action_dev)
	{
		if (!action_point_ok(c, form, space, address, "point read"))
			return false;
	}
	else if (!add_point_ref(c, form, space, address, EMITTED_NONE, &ref))
		return false;
	node.kind = spec->kind;
	node.space = (u8)space;
	node.a = EXPR_NO_CHILD;
	node.b = EXPR_NO_CHILD;
	node.c = EXPR_NO_CHILD;
	node.address = address;
	*type = form_type(spec, VAL_NUM);
	if (!add_node(c, form, node, root))
		return false;
	if (!c->action_dev)
		c->state->point_refs[ref - 1].expr_index = *root;
	return true;
}

static bool
compile_nullary(compile_t* c, s7_pointer form, const expr_form_t* spec,
		val_type_t* type, u16* root)
{
	expr_node_t node = { 0 };

	if (s7_list_length(c->ctx->sc, form) != spec->max_len)
		return fail_at(c, form, "expected (%s) with no operands", spec->name);
	node.kind = spec->kind;
	node.a = EXPR_NO_CHILD;
	node.b = EXPR_NO_CHILD;
	node.c = EXPR_NO_CHILD;
	*type = form_type(spec, VAL_NUM);
	return add_node(c, form, node, root);
}

static bool
compile_binary(compile_t* c, s7_pointer form, const expr_form_t* spec,
	       val_type_t* type, u16* root)
{
	val_type_t	lhs = VAL_NUM;
	val_type_t	rhs = VAL_NUM;
	u16		a = 0;
	u16		b = 0;
	expr_node_t	node = { 0 };

	if (s7_list_length(c->ctx->sc, form) != spec->max_len)
		return fail_at(c, form, "expected exactly two operands");
	if (!compile_expr(c, s7_cadr(form), &lhs, &a) ||
	    !compile_expr(c, s7_caddr(form), &rhs, &b))
		return false;
	if (spec->operands == OPERAND_NUMBERS &&
	    (lhs != VAL_NUM || rhs != VAL_NUM))
		return fail_at(c, form, "operands must be numbers");
	if (spec->operands == OPERAND_SAME_TYPE && lhs != rhs)
		return fail_at(c, form, "equality operands must have the same type");
	node.kind = spec->kind;
	node.a = a;
	node.b = b;
	node.c = EXPR_NO_CHILD;
	*type = form_type(spec, VAL_NUM);
	return add_node(c, form, node, root);
}

static bool
compile_logical(compile_t* c, s7_pointer form, const expr_form_t* spec,
		val_type_t* type, u16* root)
{
	val_type_t second_type = VAL_NUM;
	u16	   next = 0;

	if (s7_list_length(c->ctx->sc, form) < spec->min_len)
		return fail_at(c, form, "expected at least two operands");
	if (!compile_expr(c, s7_cadr(form), type, root))
		return false;
	if (!boolean_operand_ok(spec, *type))
		return fail_at(c, s7_cadr(form), "logical operands must be booleans");
	for (s7_pointer p = s7_cddr(form); s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer  operand = s7_car(p);
		expr_node_t node = { 0 };

		if (!compile_expr(c, operand, &second_type, &next))
			return false;
		if (!boolean_operand_ok(spec, second_type))
			return fail_at(c, operand, "logical operands must be booleans");
		node.kind = spec->kind;
		node.a = *root;
		node.b = next;
		node.c = EXPR_NO_CHILD;
		if (!add_node(c, form, node, root))
			return false;
	}
	*type = form_type(spec, VAL_NUM);
	return true;
}

static bool
compile_unary(compile_t* c, s7_pointer form, const expr_form_t* spec,
	      val_type_t* type, u16* root)
{
	val_type_t	first_type = VAL_NUM;
	u16		first = 0;
	expr_node_t	node = { 0 };

	if (s7_list_length(c->ctx->sc, form) != spec->max_len)
		return fail_at(c, form, "expected exactly one operand");
	if (!compile_expr(c, s7_cadr(form), &first_type, &first))
		return false;
	if (first_type != VAL_NUM)
		return fail_at(c, form, "operand must be a number");
	node.kind = spec->kind;
	node.a = first;
	node.b = EXPR_NO_CHILD;
	node.c = EXPR_NO_CHILD;
	*type = form_type(spec, VAL_NUM);
	return add_node(c, form, node, root);
}

static bool
compile_not(compile_t* c, s7_pointer form, const expr_form_t* spec,
	    val_type_t* type, u16* root)
{
	val_type_t	first_type = VAL_NUM;
	u16		first = 0;
	expr_node_t	node = { 0 };

	if (s7_list_length(c->ctx->sc, form) != spec->max_len)
		return fail_at(c, form, "expected exactly one operand");
	if (!compile_expr(c, s7_cadr(form), &first_type, &first))
		return false;
	if (!boolean_operand_ok(spec, first_type))
		return fail_at(c, form, "NOT operand must be a boolean");
	node.kind = spec->kind;
	node.a = first;
	node.b = EXPR_NO_CHILD;
	node.c = EXPR_NO_CHILD;
	*type = form_type(spec, VAL_NUM);
	return add_node(c, form, node, root);
}

static bool
compile_if(compile_t* c, s7_pointer form, const expr_form_t* spec,
	   val_type_t* type, u16* root)
{
	val_type_t	cond_type = VAL_NUM;
	val_type_t	then_type = VAL_NUM;
	val_type_t	else_type = VAL_NUM;
	u16		cond = 0;
	u16		then_root = 0;
	u16		else_root = 0;
	expr_node_t	node = { 0 };

	if (s7_list_length(c->ctx->sc, form) != spec->max_len)
		return fail_at(c, form, "expected (if CONDITION THEN ELSE)");
	if (!compile_expr(c, s7_cadr(form), &cond_type, &cond) ||
	    !compile_expr(c, s7_caddr(form), &then_type, &then_root) ||
	    !compile_expr(c, s7_caddr(s7_cdr(form)), &else_type, &else_root))
		return false;
	if (!boolean_operand_ok(spec, cond_type))
		return fail_at(c, s7_cadr(form), "IF condition must be a boolean");
	if (then_type != else_type)
		return fail_at(c, form, "IF branches must have the same type");
	node.kind = spec->kind;
	node.a = cond;
	node.b = then_root;
	node.c = else_root;
	*type = form_type(spec, then_type);
	return add_node(c, form, node, root);
}

/** @brief Looks up the remote a statement or expression names; fails with the list of known ones. */
static bool
find_remote(compile_t* c, s7_pointer form, s7_pointer name, u8* index)
{
	if (!s7_is_string(name))
		return fail_at(c, form, "the remote must be named by a string like \"plc\"");
	for (u32 i = 0; i < c->ctx->remote_count; i++)
	{
		if (strcmp(c->ctx->remote_names[i], s7_string(name)) != 0)
			continue;
		*index = (u8)i;
		return true;
	}
	return fail_at(c, form, "unknown remote '%s'; declare it with (remote \"%s\" ...)",
		       s7_string(name), s7_string(name));
}

/** @brief Fails when remote @p index is an MQTT publisher: remote-write and remote-read need a Modbus remote. */
static bool
modbus_remote(compile_t* c, s7_pointer form, u8 index)
{
	if (c->ctx->remote_mqtt & (1u << index))
		return fail_at(c, form, "remote '%s' is an mqtt publisher; it takes no Modbus requests",
			       c->ctx->remote_names[index]);
	return true;
}

static bool
compile_remote_state(compile_t* c, s7_pointer form, const expr_form_t* spec,
		     val_type_t* type, u16* root)
{
	expr_node_t	node = { 0 };
	u8		remote = 0;

	if (s7_list_length(c->ctx->sc, form) != 2)
		return fail_at(c, form, "expected (%s \"REMOTE\")", spec->name);
	if (!find_remote(c, form, s7_cadr(form), &remote))
		return false;
	node.kind    = spec->kind;
	node.a       = EXPR_NO_CHILD;
	node.b       = EXPR_NO_CHILD;
	node.c       = EXPR_NO_CHILD;
	node.address = remote;
	*type = form_type(spec, VAL_NUM);
	return add_node(c, form, node, root);
}

static bool
compile_expr(compile_t* c, s7_pointer form, val_type_t* type, u16* root)
{
	val_t		literal = { 0 };
	expr_node_t	node = { 0 };
	const char*	head = NULL;
	const expr_form_t* spec = NULL;

	if (s7_is_boolean(form) ||
	    s7_is_integer(form) ||
	    s7_is_real(form))
	{
		if (!parse_literal(c->ctx, form, &literal))
			return fail_at(c, form, "number literal must be finite");
		node.kind = literal.type == VAL_BOOL ? EXPR_BOOL : EXPR_NUM;
		node.literal = literal;
		*type = literal.type;
		return add_node(c, form, node, root);
	}

	if (s7_is_symbol(form))
	{
		u16 index = MACHINE_MAX_VARS;

		if (strcmp(s7_symbol_name(form), "self") == 0)
		{
			if (!c->action_dev)
				return fail_at(c, form, "self is only valid in point actions");
			if (c->no_self)
				return fail_at(c, form, "self needs a custom fault with a (target ...) point");
			node.kind = EXPR_POINT;
			node.space = (u8)c->self_space;
			node.a = EXPR_NO_CHILD;
			node.b = EXPR_NO_CHILD;
			node.c = EXPR_NO_CHILD;
			node.address = c->self_address;
			*type = space_is_bit(c->self_space) ? VAL_BOOL : VAL_NUM;
			return add_node(c, form, node, root);
		}
		index = find_var(c->def, s7_symbol_name(form));
		if (index == MACHINE_MAX_VARS)
			return fail_at(c, form, "unknown variable name");
		node.kind = EXPR_VAR;
		node.a = index;
		node.b = EXPR_NO_CHILD;
		node.c = EXPR_NO_CHILD;
		*type = c->def->vars[index].initial.type;
		return add_node(c, form, node, root);
	}

	if (!s7_is_pair(form))
		return fail_at(c, form, "unknown expression");
	head = form_head_name(form);
	if (!head)
		return fail_at(c, form, "unknown expression");
	if (statement_form(form))
		return fail_at(c, form, "statement form used as expression");
	spec = find_expr_form(head);
	if (!spec)
		return fail_at(c, form, "unknown expression form");
	return spec->compile(c, form, spec, type, root);
}

static bool
add_stmt(compile_t* c, s7_pointer form, machine_stmt_t stmt, bool top, u16 ref_index, u16* out)
{
	if (c->staged_count >= MACHINE_MAX_STATEMENTS)
		return fail_at(c, form, "MACHINE_MAX_STATEMENTS exceeded");
	*out = (u16)c->staged_count++;
	c->staged[*out] = (staged_stmt_t){
		.stmt = stmt,
		.form = form,
		.first_child_staged = NO_CHILD_SLOT,
		.next_sibling = NO_CHILD_SLOT,
		.state_index = c->state_index,
		.handler = c->handler,
		.top = top,
		.ref_index = ref_index,
	};
	return true;
}

/**
 * @brief Reads the target of a set! or an `into`: `self`, a variable or a point.
 *
 * Fills the target fields of `stmt` and `*target_type`; `*ref_index` is the machine point
 * reference to resolve at the end of the device (0 for actions, which resolve at once).
 */
static bool
parse_target(compile_t* c, s7_pointer target, const char* what, machine_stmt_t* stmt,
	     val_type_t* target_type, u16* ref_index)
{
	const char* tname = NULL;

	*ref_index = 0;
	if (s7_is_symbol(target) &&
	    strcmp(s7_symbol_name(target), "self") == 0)
	{
		if (!c->action_dev)
			return fail_at(c, target, "self is only valid in point actions");
		if (c->no_self)
			return fail_at(c, target, "self needs a custom fault with a (target ...) point");
		stmt->target_kind = TARGET_POINT;
		stmt->space = (u8)c->self_space;
		stmt->address = c->self_address;
		*target_type = space_is_bit(c->self_space) ? VAL_BOOL : VAL_NUM;
	}
	else if (s7_is_symbol(target))
	{
		tname = s7_symbol_name(target);
		if (!name_ok(tname))
			return fail_at(c, target, "bad variable name");
		stmt->var_index = find_var(c->def, tname);
		if (stmt->var_index == MACHINE_MAX_VARS)
			return fail_at(c, target, "unknown variable name");
		if (stmt->var_index < c->param_count)
			return fail_at(c, target, "a param is read-only");
		stmt->target_kind = TARGET_VAR;
		*target_type = c->def->vars[stmt->var_index].initial.type;
	}
	else if (s7_is_pair(target))
	{
		space_kind_t	space = SPACE_COUNT;
		u32		address = 0;

		if (!parse_point_form(c, target, &space, &address))
			return false;
		stmt->target_kind = TARGET_POINT;
		stmt->space = (u8)space;
		stmt->address = address;
		*target_type = space_is_bit(space) ? VAL_BOOL : VAL_NUM;
		if (c->action_dev)
		{
			if (!action_point_ok(c, target, space, address, what))
				return false;
		}
		else if (!add_point_ref(c, target, space, address, EMITTED_NONE, ref_index))
			return false;
	}
	else
		return fail_at(c, target, "%s must be a variable or a point", what);
	return true;
}

static bool
compile_set(compile_t* c, s7_pointer form, bool top)
{
	val_type_t	value_type = VAL_NUM;
	val_type_t	target_type = VAL_NUM;
	machine_stmt_t	stmt = { .kind = STMT_SET };
	u16		root = 0;
	u16		ref_index = 0;
	u16		index = 0;

	if (s7_list_length(c->ctx->sc, form) != 3)
		return fail_at(c, form, "expected (set! TARGET EXPR)");
	if (!parse_target(c, s7_cadr(form), "set! target", &stmt, &target_type, &ref_index))
		return false;
	if (!compile_expr(c, s7_caddr(form), &value_type, &root))
		return false;
	if (value_type != target_type)
		return fail_at(c, form, "assignment value has the wrong type");
	stmt.expr_root = root;
	stmt.first_child = EXPR_NO_CHILD;
	return add_stmt(c, form, stmt, top, ref_index, &index);
}

/** @brief Reads the optional trailing (unit N) of a remote statement; `form` is the statement. */
static bool
parse_remote_unit(compile_t* c, s7_pointer form, s7_pointer unit_form, machine_stmt_t* stmt)
{
	if (!is_head(unit_form, "unit") ||
	    s7_list_length(c->ctx->sc, unit_form) != 2 ||
	    !s7_is_integer(s7_cadr(unit_form)) ||
	    s7_integer(s7_cadr(unit_form)) < 1 ||
	    s7_integer(s7_cadr(unit_form)) > 247)
		return fail_at(c, form, "expected the option (unit N) with N from 1 to 247");
	stmt->remote_unit = (u8)s7_integer(s7_cadr(unit_form));
	return true;
}

/* (mqtt "TOPIC") in the place of a point: the remote must be an MQTT publisher, and it takes no unit. */
static bool
parse_remote_topic(compile_t* c, s7_pointer form, s7_pointer point, machine_stmt_t* stmt, s32 length)
{
	const char*	topic;

	if (!(c->ctx->remote_mqtt & (1u << stmt->remote)))
		return fail_at(c, form, "remote '%s' is a Modbus remote; (mqtt \"TOPIC\") needs an mqtt remote",
			       c->ctx->remote_names[stmt->remote]);
	if (s7_list_length(c->ctx->sc, point) != 2 ||
	    !s7_is_string(s7_cadr(point)))
		return fail_at(c, form, "expected (mqtt \"TOPIC\")");
	topic = s7_string(s7_cadr(point));
	if (strlen(topic) >= MACHINE_TOPIC_MAX ||
	    !mqtt_topic_name_ok(topic, (u32)strlen(topic)))
		return fail_at(c, form, "the topic must be 1 to %d bytes without '+' or '#'", MACHINE_TOPIC_MAX - 1);
	if (length == 5)
		return fail_at(c, form, "an mqtt remote takes no (unit N)");
	snprintf(stmt->remote_topic, sizeof(stmt->remote_topic), "%s", topic);
	return true;
}

/* (remote-write "NAME" (holding N) EXPR [(unit N)]) */
static bool
compile_remote_write(compile_t* c, s7_pointer form, bool top)
{
	machine_stmt_t	stmt = { .kind = STMT_REMOTE_WRITE };
	space_kind_t	space = SPACE_COUNT;
	val_type_t	value_type = VAL_NUM;
	s32		length = s7_list_length(c->ctx->sc, form);
	u16		index = 0;

	if (length != 4 && length != 5)
		return fail_at(c, form, "expected (remote-write \"REMOTE\" (holding N) VALUE [(unit N)])");
	if (!find_remote(c, form, s7_cadr(form), &stmt.remote))
		return false;
	if (is_head(s7_caddr(form), "mqtt"))
	{
		if (!parse_remote_topic(c, form, s7_caddr(form), &stmt, length) ||
		    !compile_expr(c, s7_cadddr(form), &value_type, &stmt.expr_root))
			return false;
		stmt.remote_space = (u8)(value_type == VAL_BOOL ? SPACE_COIL : SPACE_HOLDING);
		stmt.first_child  = EXPR_NO_CHILD;
		return add_stmt(c, form, stmt, top, 0, &index);
	}
	if (!modbus_remote(c, form, stmt.remote) ||
	    !parse_point_form(c, s7_caddr(form), &space, &stmt.remote_address))
		return false;
	if (space != SPACE_COIL && space != SPACE_HOLDING)
		return fail_at(c, form, "a remote can only be written at a coil or a holding register");
	stmt.remote_space = (u8)space;
	if (!compile_expr(c, s7_cadddr(form), &value_type, &stmt.expr_root))
		return false;
	if (value_type != (space == SPACE_COIL ? VAL_BOOL : VAL_NUM))
		return fail_at(c, form, "the value of a %s must be a %s", space_name(space),
			       VAL_TYPE_NAMES[space == SPACE_COIL ? VAL_BOOL : VAL_NUM]);
	if (length == 5 &&
	    !parse_remote_unit(c, form, s7_list_ref(c->ctx->sc, form, 4), &stmt))
		return false;
	stmt.first_child = EXPR_NO_CHILD;
	return add_stmt(c, form, stmt, top, 0, &index);
}

/* (remote-read "NAME" (input N) (into TARGET) [(unit N)]) */
static bool
compile_remote_read(compile_t* c, s7_pointer form, bool top)
{
	machine_stmt_t	stmt = { .kind = STMT_REMOTE_READ };
	space_kind_t	space = SPACE_COUNT;
	val_type_t	target_type = VAL_NUM;
	s7_pointer	into = NULL;
	s32		length = s7_list_length(c->ctx->sc, form);
	u16		ref_index = 0;
	u16		index = 0;

	if (length != 4 && length != 5)
		return fail_at(c, form, "expected (remote-read \"REMOTE\" (input N) (into TARGET) [(unit N)])");
	into = s7_cadddr(form);
	if (!find_remote(c, form, s7_cadr(form), &stmt.remote))
		return false;
	if (is_head(s7_caddr(form), "mqtt"))
	{
		if (!parse_remote_topic(c, form, s7_caddr(form), &stmt, length))
			return false;
	}
	else if (!modbus_remote(c, form, stmt.remote) ||
		 !parse_point_form(c, s7_caddr(form), &space, &stmt.remote_address))
		return false;
	else
		stmt.remote_space = (u8)space;
	if (!is_head(into, "into") ||
	    s7_list_length(c->ctx->sc, into) != 2)
		return fail_at(c, form, "expected (into TARGET) after the remote point");
	if (!parse_target(c, s7_cadr(into), "into target", &stmt, &target_type, &ref_index))
		return false;
	if (stmt.remote_topic[0])	/* a topic is read as what the target takes */
		stmt.remote_space = (u8)(target_type == VAL_BOOL ? SPACE_COIL : SPACE_HOLDING);
	else if (target_type != (space_is_bit(space) ? VAL_BOOL : VAL_NUM))
		return fail_at(c, form, "a %s reads a %s, the target takes a %s", space_name(space),
			       VAL_TYPE_NAMES[space_is_bit(space) ? VAL_BOOL : VAL_NUM],
			       VAL_TYPE_NAMES[target_type]);
	if (length == 5 &&
	    !parse_remote_unit(c, form, s7_list_ref(c->ctx->sc, form, 4), &stmt))
		return false;
	stmt.expr_root = EXPR_NO_CHILD;
	stmt.first_child = EXPR_NO_CHILD;
	return add_stmt(c, form, stmt, top, ref_index, &index);
}

static bool
compile_guard(compile_t* c, s7_pointer form, bool top)
{
	val_type_t	condition_type = VAL_NUM;
	machine_stmt_t	stmt = { 0 };
	u16		root = 0;
	u16		parent = 0;
	u16		previous = NO_CHILD_SLOT;

	if (s7_list_length(c->ctx->sc, form) < 3)
		return fail_at(c, form, "expected (%s CONDITION STATEMENT ...)",
			       form_head_name(form));
	if (!compile_expr(c, s7_cadr(form), &condition_type, &root))
		return false;
	if (condition_type != VAL_BOOL)
		return fail_at(c, s7_cadr(form), "condition must be a boolean");

	stmt.kind = is_head(form, "when") ? STMT_WHEN : STMT_UNLESS;
	stmt.expr_root = root;
	stmt.first_child = EXPR_NO_CHILD;
	if (!add_stmt(c, form, stmt, top, 0, &parent))
		return false;

	for (s7_pointer p = s7_cddr(form); s7_is_pair(p); p = s7_cdr(p))
	{
		u16 child = (u16)c->staged_count;

		if (!compile_stmt(c, s7_car(p), false))
			return false;
		if (previous == NO_CHILD_SLOT)
			c->staged[parent].first_child_staged = child;
		else
			c->staged[previous].next_sibling = child;
		previous = child;
	}
	return true;
}

static bool
compile_stmt(compile_t* c, s7_pointer form, bool top)
{
	if (!form_head_name(form))
		return fail_at(c, form, "expected a statement like (set! %s 1)", c->action_dev ? "self" : "v");
	if (is_head(form, "set!"))
		return compile_set(c, form, top);
	if (is_head(form, "when") || is_head(form, "unless"))
		return compile_guard(c, form, top);
	if (is_head(form, "remote-write"))
		return compile_remote_write(c, form, top);
	if (is_head(form, "remote-read"))
		return compile_remote_read(c, form, top);
	return fail_at(c, form, "expression form used as statement");
}

static void
set_handler_range(compile_t* c, u16 state_index, u8 handler, u16 first, u16 count)
{
	machine_state_def_t* state = &c->def->states[state_index];

	switch (handler)
	{
	case HANDLER_ENTER:
	{
		state->on_enter_first = first;
		state->on_enter_count = count;
	} break;
	case HANDLER_TICK:
	{
		state->on_tick_first = first;
		state->on_tick_count = count;
	} break;
	case HANDLER_EXIT:
	{
		state->on_exit_first = first;
		state->on_exit_count = count;
	} break;
	default: { INVALID_CODE_PATH; } break;	/* on-write handlers are machine-level */
	}
}

static bool
emit_stmt(compile_t* c, u32 staged_index)
{
	staged_stmt_t* staged = &c->staged[staged_index];
	u16 index = 0;

	if (c->emitted[staged_index] != EMITTED_NONE)
		return true;
	if (c->def->statement_count >= MACHINE_MAX_STATEMENTS)
		return fail_at(c, staged->form, "MACHINE_MAX_STATEMENTS exceeded");
	index = c->def->statement_count++;
	c->def->statements[index] = staged->stmt;
	c->emitted[staged_index] = index;
	if (staged->ref_index)
		c->state->ref_by_stmt[c->machine_index][index] = staged->ref_index;
	return true;
}

static bool
flatten_statements(compile_t* c)
{
	memset(c->emitted, 0xFF, sizeof(c->emitted));

	for (u16 state = 0; state < c->def->state_count; state++)
	{
		for (u8 handler = 0; handler < HANDLER_WRITE; handler++)
		{
			top_list_t* list = &c->tops[state][handler];

			if (list->count == 0)
				continue;
			for (u16 i = 0; i < list->count; i++)
			{
				if (!emit_stmt(c, list->indices[i]))
					return false;
			}
			set_handler_range(c, state, handler, c->emitted[list->indices[0]],
					  list->count);
		}
	}

	for (u16 h = 0; h < c->def->write_handler_count; h++)
	{
		top_list_t* list = &c->write_tops[h];

		if (list->count == 0)
			return fail_machine(c, "on-write", "on-write requires at least one statement");
		for (u16 i = 0; i < list->count; i++)
		{
			if (!emit_stmt(c, list->indices[i]))
				return false;
		}
		c->def->write_handlers[h].first = c->emitted[list->indices[0]];
		c->def->write_handlers[h].count = list->count;
	}

	for (u32 i = 0; i < c->staged_count; i++)
	{
		staged_stmt_t* staged = &c->staged[i];
		u16 children[MACHINE_MAX_STATEMENTS];
		u16 parent = 0;
		u16 first = 0;
		u32 count = 0;

		if (staged->first_child_staged == NO_CHILD_SLOT ||
		    c->emitted[i] == EMITTED_NONE)
			continue;
		for (u16 child = staged->first_child_staged; child != NO_CHILD_SLOT;
		     child = c->staged[child].next_sibling)
		{
			if (count >= MACHINE_MAX_STATEMENTS)
				return fail_at(c, staged->form, "MACHINE_MAX_STATEMENTS exceeded");
			children[count++] = child;
		}
		parent = c->emitted[i];
		first = c->def->statement_count;
		for (u32 j = 0; j < count; j++)
		{
			if (!emit_stmt(c, children[j]))
				return false;
		}
		c->def->statements[parent].first_child = first;
		c->def->statements[parent].child_count = (u16)count;
	}
	return true;
}

static bool
parse_var(compile_t* c, s7_pointer form, const char* head)
{
	machine_var_def_t* var = NULL;
	val_t		initial = { 0 };
	const char*	name = NULL;

	if (s7_list_length(c->ctx->sc, form) != 3 || !s7_is_symbol(s7_cadr(form)))
		return fail_at(c, form, "expected (%s NAME LITERAL)", head);
	name = s7_symbol_name(s7_cadr(form));
	if (!name_ok(name))
		return fail_at(c, s7_cadr(form), "bad variable name");
	if (strcmp(name, "self") == 0)
		return fail_at(c, s7_cadr(form), "self is a reserved name");
	if (find_var(c->def, name) != MACHINE_MAX_VARS)
		return fail_at(c, form, "duplicate variable name");
	if (c->def->var_count >= MACHINE_MAX_VARS)
		return fail_at(c, form, "MACHINE_MAX_VARS exceeded");
	if (!parse_literal(c->ctx, s7_caddr(form), &initial))
		return fail_at(c, form, "%s literal must be a finite number, #t or #f",
			       strcmp(head, "var") == 0 ? "variable" : head);
	var = &c->def->vars[c->def->var_count++];
	strcpy(var->name, name);
	var->initial = initial;
	return true;
}

static bool
parse_handler(compile_t* c, s7_pointer form)
{
	top_list_t* list = &c->tops[c->state_index][c->handler];
	s7_pointer  p    = s7_cdr(form);

	for (; s7_is_pair(p); p = s7_cdr(p))
	{
		u16 top_index = (u16)c->staged_count;

		if (!compile_stmt(c, s7_car(p), true))
			return false;
		if (list->count >= MACHINE_MAX_STATEMENTS)
			return fail_at(c, s7_car(p), "MACHINE_MAX_STATEMENTS exceeded");
		list->indices[list->count++] = top_index;
	}
	if (!s7_is_null(c->ctx->sc, p))
		return fail_at(c, form, "malformed handler form");
	return true;
}

static bool
parse_state(compile_t* c, s7_pointer form)
{
	machine_state_def_t* state = NULL;
	const char*	name = NULL;
	const char*	previous = NULL;
	char		owner[MACHINE_NAME_MAX * 2 + 32];
	bool		seen[HANDLER_COUNT] = { false };
	s7_pointer	tail = NULL;

	if (s7_list_length(c->ctx->sc, form) < 2 || !s7_is_symbol(s7_cadr(form)))
		return fail_at(c, form, "expected (state NAME HANDLER ...)");
	name = s7_symbol_name(s7_cadr(form));
	if (!name_ok(name))
		return fail_at(c, s7_cadr(form), "bad state name");
	previous = c->state_name;
	c->state_name = name;
	snprintf(owner, sizeof(owner), "machine '%s', state '%s'",
		 c->machine_name ? c->machine_name : "(unknown)", name);
	for (u16 i = 0; i < c->def->state_count; i++)
	{
		if (strcmp(c->def->states[i].name, name) == 0)
			return fail_at(c, form, "duplicate state name");
	}
	if (c->def->state_count >= MACHINE_MAX_STATES)
		return fail_at(c, form, "MACHINE_MAX_STATES exceeded");

	state = &c->def->states[c->def->state_count++];
	strcpy(state->name, name);
	c->state_index = (u16)(c->def->state_count - 1);
	c->state_name = state->name;

	tail = s7_cddr(form);
	for (s7_pointer p = tail; s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer handler_form = s7_car(p);
		bool	    found = false;

		if (is_head(handler_form, "fault"))
		{
			if (!config_parse_fault(c->ctx, handler_form, &state->faults, CONFIG_FAULT_STATE, owner))
				return false;
			continue;
		}
		for (u8 h = 0; h < HANDLER_WRITE; h++)
		{
			if (!is_head(handler_form, HANDLER_NAMES[h]))
				continue;
			if (seen[h])
				return fail_at(c, handler_form, "handler '%s' is given more than once",
					       HANDLER_NAMES[h]);
			seen[h] = true;
			c->handler = h;
			found = true;
			break;
		}
		if (!found)
			return fail_at(c, handler_form, "unknown state handler");
		if (!parse_handler(c, handler_form))
			return false;
	}
	if (!s7_is_proper_list(c->ctx->sc, form))
		return fail_at(c, form, "malformed state form");

	c->state_name = previous;
	return true;
}

static bool
parse_after_ms(compile_t* c, s7_pointer form, machine_transition_def_t* transition)
{
	s7_pointer value = s7_cadr(form);
	s64	number = 0;

	if (is_head(value, "random"))
	{
		s7_pointer min_form = NULL;
		s7_pointer max_form = NULL;
		s64	min_ms = 0;
		s64	max_ms = 0;

		if (s7_list_length(c->ctx->sc, value) != 3)
			return fail_at(c, form, "expected (after-ms (random MIN MAX))");
		min_form = s7_cadr(value);
		max_form = s7_caddr(value);
		if (!s7_is_integer(min_form) || !s7_is_integer(max_form))
			return fail_at(c, form, "random bounds must be whole numbers");
		min_ms = (s64)s7_integer(min_form);
		max_ms = (s64)s7_integer(max_form);
		if (min_ms < 1 || max_ms > 86400000)
			return fail_at(c, form, "random after-ms bounds must be between 1 and 86400000");
		if (min_ms > max_ms)
			return fail_at(c, form, "random MIN must not be greater than MAX");
		transition->after_kind = AFTER_RANDOM;
		transition->after_min_ms = (u64)min_ms;
		transition->after_max_ms = (u64)max_ms;
		return true;
	}

	if (!s7_is_integer(value))
		return fail_at(c, form, "after-ms must be a whole number or (random MIN MAX)");
	number = (s64)s7_integer(value);
	if (number < 1 || number > 86400000)
		return fail_at(c, form, "after-ms must be between 1 and 86400000");
	transition->after_kind = AFTER_LITERAL;
	transition->after_literal_ms = (u64)number;
	return true;
}

static bool
parse_transition(compile_t* c, s7_pointer form)
{
	machine_transition_def_t* transition = NULL;
	const char*	from_name = NULL;
	const char*	to_name = NULL;
	const char*	previous_state = NULL;
	u16		from = 0;
	u16		to = 0;
	bool		has_when = false;
	bool		has_after = false;
	val_type_t	condition_type = VAL_NUM;

	previous_state = c->state_name;
	if (s7_is_pair(form) &&
	    s7_is_pair(s7_cdr(form)) &&
	    s7_is_symbol(s7_cadr(form)))
		c->state_name = s7_symbol_name(s7_cadr(form));
	if (c->def->transition_count >= MACHINE_MAX_TRANSITIONS)
		return fail_at(c, form, "MACHINE_MAX_TRANSITIONS exceeded");
	if (s7_list_length(c->ctx->sc, form) < 3 ||
	    !s7_is_symbol(s7_cadr(form)) ||
	    !s7_is_symbol(s7_caddr(form)))
		return fail_at(c, form, "expected (transition FROM TO TRIGGER ...)");
	from_name = s7_symbol_name(s7_cadr(form));
	to_name = s7_symbol_name(s7_caddr(form));
	if (!name_ok(from_name) || !name_ok(to_name))
		return fail_at(c, form, "bad state name in transition");
	from = find_state(c->def, from_name);
	to = find_state(c->def, to_name);
	c->state_name = from_name;
	c->state_index = from < MACHINE_MAX_STATES ? from : 0;
	if (from == MACHINE_MAX_STATES || to == MACHINE_MAX_STATES)
		return fail_at(c, form, "unknown initial or transition state");
	transition = &c->def->transitions[c->def->transition_count];

	s7_pointer triggers = s7_cddr(s7_cdr(form));

	for (s7_pointer p = triggers; s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer	trigger = s7_car(p);
		const char*	head = form_head_name(trigger);

		if (!head || (strcmp(head, "when") != 0 && strcmp(head, "after-ms") != 0))
			return fail_at(c, trigger, "unknown transition trigger");
		if (strcmp(head, "when") == 0)
		{
			if (has_when)
				return fail_at(c, trigger, "duplicate (when ...) trigger");
			if (s7_list_length(c->ctx->sc, trigger) != 2)
				return fail_at(c, trigger, "expected (when EXPR)");
			if (!compile_expr(c, s7_cadr(trigger), &condition_type,
					  &transition->when_root))
				return false;
			if (condition_type != VAL_BOOL)
				return fail_at(c, trigger, "transition condition must be a boolean");
			has_when = true;
		}
		else
		{
			if (has_after)
				return fail_at(c, trigger, "duplicate (after-ms ...) trigger");
			if (s7_list_length(c->ctx->sc, trigger) != 2)
				return fail_at(c, trigger,
					       "expected (after-ms MS) or (after-ms (random MIN MAX))");
			if (!parse_after_ms(c, trigger, transition))
				return false;
			has_after = true;
		}
	}
	if (!has_when && !has_after)
		return fail_at(c, form, "transition has no trigger");
	transition->from = from;
	transition->to = to;
	transition->has_when = has_when;
	if (!has_after)
		transition->after_kind = AFTER_NONE;
	c->def->transition_count++;
	c->state_name = previous_state;
	return true;
}

static bool
parse_state_register(compile_t* c, s7_pointer form)
{
	space_kind_t	space = SPACE_COUNT;
	u32		address = 0;
	u16		ref = 0;

	if (s7_list_length(c->ctx->sc, form) != 2)
		return fail_at(c, form, "expected (state-register (holding N)) or (state-register (input N))");
	if (c->def->has_state_register)
		return fail_at(c, form, "state register is given more than once");
	if (!parse_point_form(c, s7_cadr(form), &space, &address))
		return false;
	if (space != SPACE_HOLDING && space != SPACE_INPUT)
		return fail_at(c, form, "state register must name a holding or input point");
	if (!add_point_ref(c, s7_cadr(form), space, address, EMITTED_NONE, &ref))
		return false;

	c->def->has_state_register = true;
	c->def->state_register_space = (u8)space;
	c->def->state_register_address = address;
	c->state->state_register_ref[c->machine_index] = ref;
	return true;
}

static bool
parse_on_write(compile_t* c, s7_pointer form)
{
	space_kind_t	space = SPACE_COUNT;
	u32		address = 0;
	u16		ref = 0;
	u16		handler = 0;
	top_list_t*	list = NULL;
	const char*	previous_state = c->state_name;

	c->state_name = NULL;
	/* On-write is machine-level: keep its refs out of state-name lookups. */
	c->state_index = MACHINE_MAX_STATES;
	c->handler = HANDLER_WRITE;
	if (s7_list_length(c->ctx->sc, form) < 3)
		return fail_at(c, form, "expected (on-write POINT STATEMENT ...)");
	if (!parse_point_form(c, s7_cadr(form), &space, &address))
		return false;
	for (u16 i = 0; i < c->def->write_handler_count; i++)
	{
		const machine_write_handler_t* other = &c->def->write_handlers[i];

		if (other->space == (u8)space && other->address == address)
			return fail_at(c, s7_cadr(form), "on-write is given more than once for the same point");
	}
	if (c->def->write_handler_count >= MACHINE_MAX_WRITE_HANDLERS)
		return fail_at(c, form, "MACHINE_MAX_WRITE_HANDLERS exceeded");
	if (!add_point_ref(c, s7_cadr(form), space, address, EMITTED_NONE, &ref))
		return false;

	handler = c->def->write_handler_count++;
	c->def->write_handlers[handler] = (machine_write_handler_t){
		.space = (u8)space,
		.address = address,
	};
	c->state->write_ref[c->machine_index][handler] = ref;
	list = &c->write_tops[handler];
	for (s7_pointer p = s7_cddr(form); s7_is_pair(p); p = s7_cdr(p))
	{
		u16 top_index = (u16)c->staged_count;

		if (!compile_stmt(c, s7_car(p), true))
			return false;
		if (list->count >= MACHINE_MAX_STATEMENTS)
			return fail_at(c, s7_car(p), "MACHINE_MAX_STATEMENTS exceeded");
		list->indices[list->count++] = top_index;
	}
	if (list->count == 0)
		return fail_at(c, form, "on-write requires at least one statement");
	if (!s7_is_proper_list(c->ctx->sc, form))
		return fail_at(c, form, "malformed on-write form");

	c->state_name = previous_state;
	return true;
}

static bool
parse_machine(compile_t* c, s7_pointer form, const char* machine_text, device_t* dev)
{
	const char*	initial_name = NULL;
	const char*	previous_state = NULL;
	long		len = s7_list_length(c->ctx->sc, form);
	enum { PHASE_VAR, PHASE_STATE, PHASE_TRANSITION } phase = PHASE_VAR;
	bool		seen_item = false;
	bool		seen_on_write = false;
	s7_pointer	tail = NULL;
	s7_pointer	p    = NULL;
	const char*	error = NULL;

	if (len < 3 || !s7_is_symbol(s7_cadr(form)))
		return form_fail(c->ctx, "%s: expected (machine NAME (initial STATE) ...)", machine_text);
	{
		const char* name = s7_symbol_name(s7_cadr(form));

		if (!name_ok(name))
			return form_fail(c->ctx, "%s: bad machine name", machine_text);
		for (u16 i = 0; i < dev->machines->count; i++)
		{
			if (strcmp(dev->machines->defs[i].name, name) == 0)
				return form_fail(c->ctx, "%s: machine '%s' is defined more than once",
						 machine_text, name);
		}
		strcpy(c->def->name, name);
	}
	c->machine_name = c->def->name;
	c->machine_index = dev->machines->count;

	if (!is_head(s7_caddr(form), "initial") ||
	    s7_list_length(c->ctx->sc, s7_caddr(form)) != 2 ||
	    !s7_is_symbol(s7_cadr(s7_caddr(form))))
		return fail_machine(c, machine_text, "expected (initial STATE)");
	initial_name = s7_symbol_name(s7_cadr(s7_caddr(form)));
	if (!name_ok(initial_name))
		return fail_machine(c, machine_text, "bad initial state name");

	tail = s7_cddr(s7_cdr(form));
	for (p = tail; s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer	item = s7_car(p);
		const char*	head = form_head_name(item);

		if (!head)
			return fail_machine(c, machine_text,
					    "expected (var ...), (state-register ...), (state ...), "
					    "(on-write ...) or (transition ...)");
		if (strcmp(head, "state-register") == 0)
		{
			if (seen_item || c->def->has_state_register)
				return fail_machine(c, form_text(c->ctx, item),
						    "state-register must immediately follow (initial STATE)");
			seen_item = true;
			if (!parse_state_register(c, item))
				return false;
			continue;
		}
		seen_item = true;
		if (strcmp(head, "var") == 0)
		{
			if (phase != PHASE_VAR)
				return fail_machine(c, form_text(c->ctx, item),
						    "var must precede states and transitions");
			if (!parse_var(c, item, "var"))
				return false;
			continue;
		}
		if (strcmp(head, "state") == 0)
		{
			if (phase == PHASE_TRANSITION)
				return fail_machine(c, form_text(c->ctx, item),
						    "state must precede transitions");
			if (seen_on_write)
				return fail_machine(c, form_text(c->ctx, item),
						    "state must precede on-write handlers");
			phase = PHASE_STATE;
			if (!parse_state(c, item))
				return false;
			continue;
		}
		if (strcmp(head, "on-write") == 0)
		{
			if (phase != PHASE_STATE)
				return fail_machine(c, form_text(c->ctx, item),
						    "on-write must follow states and precede transitions");
			seen_on_write = true;
			if (!parse_on_write(c, item))
				return false;
			continue;
		}
		if (strcmp(head, "transition") == 0)
		{
			phase = PHASE_TRANSITION;
			if (!parse_transition(c, item))
				return false;
			continue;
		}
		return fail_machine(c, form_text(c->ctx, item), "unknown machine form");
	}
	if (!s7_is_null(c->ctx->sc, p))
		return fail_machine(c, machine_text, "malformed machine form");
	if (c->def->state_count == 0)
		return fail_machine(c, machine_text, "machine has no states");

	previous_state = c->state_name;
	c->state_name = initial_name;
	c->def->initial_state = find_state(c->def, initial_name);
	if (c->def->initial_state == MACHINE_MAX_STATES)
		error = "unknown initial state";
	c->state_name = previous_state;
	if (error)
		return fail_at(c, s7_cadr(s7_caddr(form)), "%s", error);

	if (!flatten_statements(c))
		return false;
	error = device_add_machine(dev, c->def);
	if (error)
		return form_fail(c->ctx, "%s: %s", machine_text, error);
	return true;
}

bool
config_machine_add(form_ctx_t* ctx, s7_pointer form, device_t* dev)
{
	FORM_SCOPE(ctx, form);
	compile_t		c = { 0 };
	machine_def_t		def = { 0 };
	machine_state_t*	state = NULL;
	const char*		text = NULL;
	const char*		error = NULL;

	error = device_machines_prepare(dev);
	if (error)
		return form_fail(ctx, "%s", error);
	if (dev->machines->count >= MACHINE_MAX_MACHINES)
		return form_fail(ctx, "%s: too many machines on one device (max %d)",
				 form_text(ctx, form), MACHINE_MAX_MACHINES);
	state = get_machine_state(ctx);
	if (!state)
		return false;
	text = copy_form_text(ctx, form);
	if (!text)
		return false;
	c.ctx = ctx;
	c.state = state;
	c.def = &def;
	if (!parse_machine(&c, form, text, dev))
		return false;
	error = device_script_note(dev, DEVICE_SCRIPT_MACHINE, 0, 0, NULL, text, NULL);
	if (error)
		return form_fail(ctx, "%s", error);
	return true;
}

/** @brief Heads a body cannot start a use of a defined action with. */
static inline bool
action_body_head(const char* head)
{
	return strcmp(head, "set!") == 0 ||
	       strcmp(head, "remote-write") == 0 ||
	       strcmp(head, "remote-read") == 0 ||
	       strcmp(head, "when") == 0 ||
	       strcmp(head, "unless") == 0 ||
	       strcmp(head, "var") == 0 ||
	       strcmp(head, "param") == 0;
}

/**
 * @brief Reads the (param ...) and (var ...) items at the start of an action body.
 *
 * Stops at the first other item and returns it in `rest`.
 */
static bool
parse_action_header(compile_t* c, s7_pointer items, bool allow_param, s7_pointer* rest)
{
	bool		seen_var = false;
	s7_pointer	p = items;

	for (; s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer item = s7_car(p);

		if (is_head(item, "param"))
		{
			if (!allow_param)
				return fail_at(c, item, "param is only valid in define-action");
			if (seen_var)
				return fail_at(c, item, "param must precede var");
			if (!parse_var(c, item, "param"))
				return false;
			c->param_count++;
		}
		else if (is_head(item, "var"))
		{
			seen_var = true;
			if (!parse_var(c, item, "var"))
				return false;
		}
		else
			break;
	}
	*rest = p;
	return true;
}

bool
config_action_define(form_ctx_t* ctx, s7_pointer form)
{
	FORM_SCOPE(ctx, form);
	machine_state_t* state = get_machine_state(ctx);
	compile_t	c = { 0 };
	machine_def_t	def = { 0 };
	char		owner[MACHINE_NAME_MAX + 32];
	const char*	name = NULL;
	s7_pointer	rest = NULL;
	u32		statements = 0;

	if (!state)
		return false;
	if (s7_list_length(ctx->sc, form) < 3 ||
	    !s7_is_string(s7_cadr(form)))
		return form_fail(ctx, "%s: expected (define-action \"NAME\" ITEM ... STATEMENT ...)",
				 form_text(ctx, form));
	name = s7_string(s7_cadr(form));
	if (!name_ok(name) ||
	    find_expr_form(name) ||
	    action_body_head(name) ||
	    strcmp(name, "self") == 0)
		return form_fail(ctx, "define-action: bad action name '%s' (lowercase letters, digits and -, not a statement, expression, var, param or self)",
				 name);
	for (u16 i = 0; i < state->action_def_count; i++)
	{
		if (strcmp(state->action_defs[i].name, name) == 0)
			return form_fail(ctx, "define-action '%s' is defined more than once", name);
	}
	if (state->action_def_count >= ACTION_MAX_DEFS)
		return form_fail(ctx, "too many define-action forms (max %d)", ACTION_MAX_DEFS);

	snprintf(owner, sizeof(owner), "define-action '%s'", name);
	c.ctx = ctx;
	c.state = state;
	c.def = &def;
	c.owner = owner;
	if (!parse_action_header(&c, s7_cddr(form), true, &rest))
		return false;
	for (s7_pointer p = rest; s7_is_pair(p); p = s7_cdr(p))
	{
		if (!statement_form(s7_car(p)))
			return fail_at(&c, s7_car(p), "expected a statement like (set! self 1); param and var must come first");
		statements++;
	}
	if (statements == 0)
		return form_fail(ctx, "%s: an action needs at least one statement", owner);

	strcpy(state->action_defs[state->action_def_count].name, name);
	state->action_defs[state->action_def_count++].body = s7_cddr(form);
	return true;
}

bool
config_action_defer(form_ctx_t* ctx, space_kind_t space, u32 address, const char* name,
		    action_event_t event, s7_pointer form)
{
	machine_state_t* state = get_machine_state(ctx);

	if (!state)
		return false;
	if (state->action_pending_count >= ACTION_MAX_INSTANCES)
		return form_fail(ctx, "too many point actions on one device (max %d)", ACTION_MAX_INSTANCES);
	state->action_pending[state->action_pending_count++] = (action_pending_t){
		.space = space,
		.address = address,
		.name = name,
		.event = event,
		.body = s7_cdr(form),
		.at = form,
	};
	return true;
}

/* Names the owner of a point action in an error: the point name when it has one, its table and
 * address otherwise (a point a program built). */
static void
action_owner(char* out, u32 size, const device_t* dev, const action_pending_t* pending,
	     const char* action)
{
	if (pending->name)
	{
		if (action)
			snprintf(out, size, "device '%s': point '%s' %s (action '%s')",
				 dev->name, pending->name, ACTION_EVENT_NAMES[pending->event], action);
		else
			snprintf(out, size, "device '%s': point '%s' %s", dev->name, pending->name,
				 ACTION_EVENT_NAMES[pending->event]);
		return;
	}
	if (action)
		snprintf(out, size, "device '%s': %s %u %s (action '%s')", dev->name,
			 space_name(pending->space), pending->address,
			 ACTION_EVENT_NAMES[pending->event], action);
	else
		snprintf(out, size, "device '%s': %s %u %s", dev->name, space_name(pending->space),
			 pending->address, ACTION_EVENT_NAMES[pending->event]);
}

/** @brief Keeps the text of a point action on its device, under the name of the point (or its table and address). */
static bool
keep_action_text(form_ctx_t* ctx, const device_t* dev, const action_pending_t* pending)
{
	const char*	body = form_list_text(ctx, pending->body, NULL);
	char		fallback[48];
	const char*	name = pending->name;
	const char*	error;

	if (!body)
		return false;
	if (!name)
	{
		snprintf(fallback, sizeof(fallback), "%s %u", space_name(pending->space), pending->address);
		name = fallback;
	}
	error = device_script_note((device_t*)dev, DEVICE_SCRIPT_POINT_ACTION, (u8)pending->event, 0, name, body, NULL);
	return error ? form_fail(ctx, "device '%s': %s", dev->name, error) : true;
}

static bool
compile_pending_action(form_ctx_t* ctx, machine_state_t* state, device_t* dev,
		       const action_pending_t* pending)
{
	FORM_SCOPE(ctx, pending->at);
	compile_t	c = { 0 };
	machine_def_t	def = { 0 };
	char		owner[MACHINE_NAME_MAX + 128];
	const action_def_t* adef = NULL;
	s7_scheme*	sc = ctx->sc;
	s7_pointer	first = s7_is_pair(pending->body) ? s7_car(pending->body) : s7_nil(sc);
	const char*	head = form_head_name(first);
	const char*	error = NULL;
	s7_pointer	rest = NULL;
	top_list_t*	list = &c.tops[0][HANDLER_TICK];
	u32		given = 0;

	action_owner(owner, sizeof(owner), dev, pending, NULL);
	c.ctx = ctx;
	c.state = state;
	c.def = &def;
	c.action_dev = dev;
	c.self_space = pending->space;
	c.self_address = pending->address;
	c.owner = owner;
	def.state_count = 1;
	strcpy(def.states[0].name, "action");
	c.handler = HANDLER_TICK;

	if (!s7_is_pair(first))
	{
		const char* name = s7_is_symbol(first) ? s7_symbol_name(first) : NULL;

		for (u16 i = 0; name && i < state->action_def_count; i++)
		{
			if (strcmp(state->action_defs[i].name, name) == 0)
				return form_fail(ctx, "%s: %s is a defined action; call it as a form: (%s)",
						 owner, name, name);
		}
		return form_fail(ctx, "%s: expected a defined action like (counter (step 5)) or statements"
				 " like (set! self 1), got %s",
				 owner, form_text(ctx, first));
	}

	if (head &&
	    s7_is_null(sc, s7_cdr(pending->body)) &&
	    !action_body_head(head))
	{
		for (u16 i = 0; i < state->action_def_count; i++)
		{
			if (strcmp(state->action_defs[i].name, head) == 0)
				adef = &state->action_defs[i];
		}
		if (!adef)
			return form_fail(ctx, "%s: unknown action %s", owner, head);
		action_owner(owner, sizeof(owner), dev, pending, adef->name);
		if (!parse_action_header(&c, adef->body, true, &rest))
			return false;
		for (s7_pointer p = s7_cdr(first); s7_is_pair(p); p = s7_cdr(p))
		{
			s7_pointer	arg = s7_car(p);
			const char*	pname = NULL;
			val_t		value = { 0 };
			u16		index = 0;

			if (s7_list_length(sc, arg) != 2 ||
			    !s7_is_symbol(s7_car(arg)))
				return fail_at(&c, arg, "expected (PARAM VALUE)");
			pname = s7_symbol_name(s7_car(arg));
			index = find_var(&def, pname);
			if (index >= c.param_count)
				return fail_at(&c, arg, "unknown param '%s' for action '%s'", pname,
					       adef->name);
			if ((given & (1u << index)) != 0)
				return fail_at(&c, arg, "param '%s' is given more than once", pname);
			given |= 1u << index;
			if (!parse_literal(ctx, s7_cadr(arg), &value))
				return fail_at(&c, arg, "param value must be a finite number, #t or #f");
			if (value.type != def.vars[index].initial.type)
				return fail_at(&c, arg, "param '%s' takes a %s", pname,
					       VAL_TYPE_NAMES[def.vars[index].initial.type]);
			def.vars[index].initial = value;
		}
	}
	else if (!parse_action_header(&c, pending->body, false, &rest))
		return false;

	for (s7_pointer p = rest; s7_is_pair(p); p = s7_cdr(p))
	{
		u16 top_index = (u16)c.staged_count;

		if (!compile_stmt(&c, s7_car(p), true))
			return false;
		if (list->count >= MACHINE_MAX_STATEMENTS)
			return fail_at(&c, s7_car(p), "MACHINE_MAX_STATEMENTS exceeded");
		list->indices[list->count++] = top_index;
	}
	if (list->count == 0)
		return form_fail(ctx, "%s: an action needs at least one statement", owner);
	if (!flatten_statements(&c))
		return false;
	error = device_add_action(dev, pending->space, pending->address, pending->event,
				  adef ? adef->name : "", c.param_count, &def);
	if (error)
		return form_fail(ctx, "%s: %s", owner, error);
	return keep_action_text(ctx, dev, pending);
}

bool
config_fault_defer(form_ctx_t* ctx, s7_pointer item, const fault_custom_t* fault, s7_pointer run,
		   s7_pointer other)
{
	FORM_SCOPE(ctx, item);
	machine_state_t* state = get_machine_state(ctx);

	if (!state ||
	    !fault)
		return false;
	for (u8 i = 0; i < state->fault_pending_count; i++)
	{
		if (strcmp(state->fault_pending[i].fault.name, fault->name) == 0)
			return form_fail(ctx, "%s: device already has a custom fault named '%s'",
					 form_text(ctx, item), fault->name);
	}
	if (state->fault_pending_count >= FAULT_MAX_CUSTOM)
		return form_fail(ctx, "%s: a device can have at most %d custom faults",
				 form_text(ctx, item), (int)FAULT_MAX_CUSTOM);
	state->fault_pending[state->fault_pending_count++] = (fault_pending_t){
		.fault = *fault,
		.run = run,
		.other = other,
		.at = item,
	};
	return true;
}

/**
 * @brief Compiles the first `count` statements of `body` into `inst`; `self_point` names the point
 *        `self` stands for, NULL when the script has none.
 */
static bool
compile_script(form_ctx_t* ctx, machine_state_t* state, device_t* dev, const char* owner,
	       const fault_target_t* self_point, s7_pointer body, u32 count, action_instance_t* inst)
{
	compile_t	c = { 0 };
	machine_def_t	def = { 0 };
	const char*	error = NULL;
	top_list_t*	list = &c.tops[0][HANDLER_TICK];

	c.ctx = ctx;
	c.state = state;
	c.def = &def;
	c.action_dev = dev;
	c.owner = owner;
	if (self_point &&
	    self_point->kind == FAULT_TARGET_POINT)
	{
		c.self_space = (space_kind_t)self_point->space;
		c.self_address = self_point->address;
	}
	else
		c.no_self = true;
	def.state_count = 1;
	strcpy(def.states[0].name, "action");
	c.handler = HANDLER_TICK;
	for (s7_pointer p = body; count > 0 && s7_is_pair(p); p = s7_cdr(p), count--)
	{
		u16 top_index = (u16)c.staged_count;

		if (!compile_stmt(&c, s7_car(p), true))
			return false;
		if (list->count >= MACHINE_MAX_STATEMENTS)
			return fail_at(&c, s7_car(p), "MACHINE_MAX_STATEMENTS exceeded");
		list->indices[list->count++] = top_index;
	}
	if (list->count == 0)
		return form_fail(ctx, "%s: needs at least one statement", owner);
	if (!flatten_statements(&c))
		return false;
	error = device_script_make(dev, inst, &def);
	if (error)
		return form_fail(ctx, "%s: %s", owner, error);
	return true;
}

/** @brief Compiles the statements `body` of one custom fault body into `inst`. */
static bool
compile_fault_body(form_ctx_t* ctx, machine_state_t* state, device_t* dev,
		   const fault_custom_t* fault, const char* which, s7_pointer body,
		   action_instance_t* inst)
{
	char owner[MACHINE_NAME_MAX + 128];

	snprintf(owner, sizeof(owner), "device '%s': custom fault '%s' %s", dev->name, fault->name,
		 which);
	return compile_script(ctx, state, dev, owner, &fault->target, body,
			      (u32)s7_list_length(ctx->sc, body), inst);
}

bool
config_function_defer(form_ctx_t* ctx, s7_pointer entry, u8 code, u8 case_index, s7_pointer body,
		      u32 count)
{
	machine_state_t* state = get_machine_state(ctx);

	if (!state)
		return false;
	state->function_pending[state->function_pending_count++] = (function_pending_t){
		.code = code,
		.case_index = case_index,
		.count = count,
		.body = body,
		.at = entry,
	};
	return true;
}

static bool
compile_pending_function(form_ctx_t* ctx, machine_state_t* state, device_t* dev,
			 const function_pending_t* pending)
{
	FORM_SCOPE(ctx, pending->at);
	char			owner[MACHINE_NAME_MAX + 128];
	action_instance_t*	inst = NULL;

	for (u32 f = 0; f < dev->function_count; f++)
	{
		device_function_t* fc = &dev->functions[f];

		if (fc->modbus_code != pending->code)
			continue;
		snprintf(owner, sizeof(owner), "device '%s': function '%s' case %u", dev->name, fc->name,
			 pending->case_index + 1u);
		inst = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, action_instance_t, 1, _Alignof(action_instance_t));
		if (!inst)
			return form_fail(ctx, "%s: out of memory while storing compiled statements", owner);
		memset(inst, 0, sizeof(*inst));
		if (!compile_script(ctx, state, dev, owner, NULL, pending->body, pending->count, inst))
			return false;
		fc->cases[pending->case_index].script = inst;
		return true;
	}
	return form_fail(ctx, "device '%s': a function with code %u was not found", dev->name, pending->code);
}

/** @brief Keeps the text of a custom fault's `do` and `else` statements on its device. */
static bool
keep_fault_text(form_ctx_t* ctx, device_t* dev, const fault_custom_t* fault, const fault_pending_t* pending)
{
	const char*	run = form_list_text(ctx, pending->run, NULL);
	const char*	other = pending->other ? form_list_text(ctx, pending->other, NULL) : NULL;
	const char*	error;

	if (!run ||
	    (pending->other && !other))
		return false;
	error = device_script_note(dev, DEVICE_SCRIPT_FAULT, 0, 0, fault->name, run, other);
	return error ? form_fail(ctx, "device '%s': custom fault '%s': %s", dev->name, fault->name, error) : true;
}

static bool
compile_pending_fault(form_ctx_t* ctx, machine_state_t* state, device_t* dev,
		      fault_pending_t* pending)
{
	FORM_SCOPE(ctx, pending->at);
	action_instance_t	run = { 0 };
	action_instance_t	other = { 0 };
	fault_custom_t*		fault = &pending->fault;
	const char*		error = NULL;

	if (fault->target.kind == FAULT_TARGET_POINT &&
	    device_find_point(dev, (space_kind_t)fault->target.space, fault->target.address) ==
	    DEVICE_MAX_POINTS)
		return form_fail(ctx, "device '%s': custom fault '%s': target %s %u must name the first "
				      "address of a configured point", dev->name, fault->name,
				 space_name((space_kind_t)fault->target.space), fault->target.address);
	if (!compile_fault_body(ctx, state, dev, fault, "do", pending->run, &run) ||
	    (pending->other &&
	     !compile_fault_body(ctx, state, dev, fault, "else", pending->other, &other)))
		return false;
	error = device_install_fault_script(dev, fault, &run, pending->other ? &other : NULL);
	if (error)
		return form_fail(ctx, "device '%s': custom fault '%s': %s", dev->name, fault->name, error);
	return keep_fault_text(ctx, dev, fault, pending);
}

bool
config_action_compile(form_ctx_t* ctx, device_t* dev)
{
	machine_state_t* state = ctx->machine_state;

	if (!state)
		return true;
	for (u16 i = 0; i < state->action_pending_count; i++)
	{
		if (!compile_pending_action(ctx, state, dev, &state->action_pending[i]))
			return false;
	}
	state->action_pending_count = 0;
	for (u8 i = 0; i < state->fault_pending_count; i++)
	{
		if (!compile_pending_fault(ctx, state, dev, &state->fault_pending[i]))
			return false;
	}
	state->fault_pending_count = 0;
	for (u16 i = 0; i < state->function_pending_count; i++)
	{
		if (!compile_pending_function(ctx, state, dev, &state->function_pending[i]))
			return false;
	}
	state->function_pending_count = 0;
	return true;
}

bool
config_action_finalize(form_ctx_t* ctx, device_t* dev)
{
	const char* error = device_finalize_actions(dev);

	if (error)
		return form_fail(ctx, "device '%s': %s", dev->name, error);
	return true;
}

static inline const char*
ref_state_name(const machine_def_t* def, const point_ref_t* ref)
{
	return ref && ref->state_index < def->state_count ?
	       def->states[ref->state_index].name : "(none)";
}

static const point_ref_t*
find_expr_ref(const machine_state_t* state, u16 machine_index, u16 expr_index)
{
	for (u32 i = 0; i < state->point_ref_count; i++)
	{
		const point_ref_t* ref = &state->point_refs[i];

		if (ref->machine_index == machine_index && ref->expr_index == expr_index)
			return ref;
	}
	return NULL;
}

static bool
check_expr_points(form_ctx_t* ctx, const machine_state_t* state, const device_t* dev,
		  u16 machine_index, const machine_def_t* def)
{
	for (u16 i = 0; i < def->node_count; i++)
	{
		const expr_node_t* node = &def->nodes[i];
		const point_ref_t* ref = NULL;
		const char* text = NULL;
		const char* state_name = NULL;
		u32 index = 0;

		if (node->kind != EXPR_POINT)
			continue;
		index = device_find_point(dev, (space_kind_t)node->space, node->address);
		if (index != DEVICE_MAX_POINTS &&
		    dev->points[index].type != VT_STRING)
			continue;
		ref = find_expr_ref(state, machine_index, i);
		text = ref ? ref->text : def->name;
		state_name = ref_state_name(def, ref);
		if (index != DEVICE_MAX_POINTS)
			return form_fail(ctx, "%s: machine '%s', state '%s': a string point has no number to read",
					 text, def->name, state_name);
		return form_fail(ctx, "%s: machine '%s', state '%s': point read must name the first address of a configured point",
				 text, def->name, state_name);
	}
	return true;
}

static bool
check_set_points(form_ctx_t* ctx, const machine_state_t* state, const device_t* dev,
		 u16 machine_index, const machine_def_t* def, u8* owners)
{
	for (u16 i = 0; i < def->statement_count; i++)
	{
		const machine_stmt_t* stmt = &def->statements[i];
		machine_target_result_t target = { 0 };
		u16 ref_index = 0;
		const point_ref_t* ref = NULL;
		const char* text = NULL;
		const char* state_name = NULL;

		if ((stmt->kind != STMT_SET && stmt->kind != STMT_REMOTE_READ) ||
		    stmt->target_kind != TARGET_POINT)
			continue;
		target = machine_check_target_point(dev, (space_kind_t)stmt->space,
						   stmt->address, owners,
						   (u8)(machine_index + 1));
		ref_index = state->ref_by_stmt[machine_index][i];
		if (ref_index)
			ref = &state->point_refs[ref_index - 1];
		text = ref ? ref->text : def->name;
		state_name = ref_state_name(def, ref);
		switch (target.status)
		{
		case MACHINE_TARGET_OK: {} break;
		case MACHINE_TARGET_NOT_FOUND:
		{
			return form_fail(ctx, "%s: machine '%s', state '%s': point %s %u is not the first address of a configured point",
					 text, def->name, state_name,
					 space_name((space_kind_t)stmt->space), stmt->address);
		} break;
		case MACHINE_TARGET_STRING:
		{
			return form_fail(ctx, "%s: machine '%s', state '%s': machine cannot drive a string point",
					 text, def->name, state_name);
		} break;
		case MACHINE_TARGET_RAMP:
		{
			return form_fail(ctx, "%s: machine '%s', state '%s': machine cannot drive a ramp or modeled point",
					 text, def->name, state_name);
		} break;
		case MACHINE_TARGET_CONFLICT:
		{
			return form_fail(ctx, "%s: machine '%s', state '%s': point %s %u is already driven by another machine",
					 text, def->name, state_name,
					 space_name((space_kind_t)stmt->space), stmt->address);
		} break;
		default: { INVALID_CODE_PATH; } break;
		}
	}
	return true;
}

static inline const char*
ref_text(const machine_state_t* state, u16 ref_index)
{
	return ref_index ? state->point_refs[ref_index - 1].text : NULL;
}

static bool
check_state_registers(form_ctx_t* ctx, const machine_state_t* state, const device_t* dev,
		      const u8* set_owners, u8* reg_owners)
{
	for (u16 m = 0; m < dev->machines->count; m++)
	{
		const machine_def_t* def = &dev->machines->defs[m];
		const point_ref_t* ref = NULL;
		const char* text = NULL;
		u32 index = 0;

		if (!def->has_state_register)
			continue;
		ref = state->state_register_ref[m] ?
		      &state->point_refs[state->state_register_ref[m] - 1] : NULL;
		text = ref ? ref->text : "(state-register)";
		index = device_find_point(dev, (space_kind_t)def->state_register_space,
					  def->state_register_address);
		if (index == DEVICE_MAX_POINTS)
			return form_fail(ctx, "machine '%s': %s: state register must name the first address "
					      "of a configured point", def->name, text);
		if (dev->points[index].type == VT_STRING)
			return form_fail(ctx, "machine '%s': %s: state register cannot name a string point",
					 def->name, text);
		if (point_is_timed(&dev->points[index]))
			return form_fail(ctx, "machine '%s': %s: state register cannot name a ramp or modeled point",
					 def->name, text);
		if (set_owners[index] != 0)
			return form_fail(ctx, "machine '%s': %s: state register cannot name a point driven "
					      "by a machine", def->name, text);
		if (reg_owners[index] != 0)
			return form_fail(ctx, "machine '%s': %s: state register point is already used by "
					      "another machine", def->name, text);
		reg_owners[index] = (u8)(m + 1);
	}
	return true;
}

static bool
check_write_targets(form_ctx_t* ctx, const machine_state_t* state, const device_t* dev,
		    const u8* set_owners, const u8* reg_owners)
{
	for (u16 m = 0; m < dev->machines->count; m++)
	{
		const machine_def_t* def = &dev->machines->defs[m];

		for (u16 w = 0; w < def->write_handler_count; w++)
		{
			const machine_write_handler_t* h = &def->write_handlers[w];
			const char* text = ref_text(state, state->write_ref[m][w]);
			u32 index = device_find_point(dev, (space_kind_t)h->space, h->address);

			if (!text)
				text = "(on-write)";
			if (index == DEVICE_MAX_POINTS)
				return form_fail(ctx, "machine '%s': %s: on-write target must name the first "
						      "address of a configured point", def->name, text);
			if (dev->points[index].type == VT_STRING)
				return form_fail(ctx, "machine '%s': %s: on-write cannot watch a string point",
						 def->name, text);
			if (set_owners[index] != 0 ||
			    reg_owners[index] != 0 ||
			    dev->points[index].kind == POINT_MACHINE)
				return form_fail(ctx, "machine '%s': %s: on-write cannot watch a "
						      "machine-driven point", def->name, text);
		}
	}
	return true;
}

static bool
check_points(form_ctx_t* ctx, const machine_state_t* state, const device_t* dev)
{
	u8 set_owners[DEVICE_MAX_POINTS] = { 0 };
	u8 reg_owners[DEVICE_MAX_POINTS] = { 0 };

	for (u16 m = 0; m < dev->machines->count; m++)
	{
		const machine_def_t* def = &dev->machines->defs[m];

		if (!check_expr_points(ctx, state, dev, m, def) ||
		    !check_set_points(ctx, state, dev, m, def, set_owners))
			return false;
	}
	if (!check_state_registers(ctx, state, dev, set_owners, reg_owners))
		return false;
	return check_write_targets(ctx, state, dev, set_owners, reg_owners);
}

bool
config_machine_check_points(form_ctx_t* ctx, device_t* dev)
{
	if (!dev || !dev->machines)
		return true;
	if (ctx->machine_state && !check_points(ctx, ctx->machine_state, dev))
		return false;
	/* The same scratch state is reused for the next device. */
	if (ctx->machine_state)
	{
		machine_state_t* state = ctx->machine_state;

		state->point_ref_count = 0;
		memset(state->ref_by_stmt, 0, sizeof(state->ref_by_stmt));
		memset(state->state_register_ref, 0, sizeof(state->state_register_ref));
		memset(state->write_ref, 0, sizeof(state->write_ref));
	}
	return true;
}

bool
config_machine_finalize(form_ctx_t* ctx, device_t* dev)
{
	const char* error = NULL;

	if (!dev || !dev->machines)
		return true;
	error = device_finalize_machines(dev);
	if (error)
		return form_fail(ctx, "machine definitions: %s", error);
	return true;
}
