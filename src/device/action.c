/**
 * @file
 * @brief Point actions: storage, execution and parameters.
 */
#include "device/action.h"
#include "util/log.h"
#include <stdio.h>
#include <string.h>

static char error_text[256];

static bool	fault_script_run(void* user, device_t* dev, const fault_target_t* target,
				 const fault_request_t* request, bool fired);

const char* const ACTION_EVENT_NAMES[ACTION_EVENT_COUNT] = {
	[ACTION_ON_READ]  = "on-read",
	[ACTION_ON_WRITE] = "on-write",
};

static inline bool
before(space_kind_t space, u32 address, action_event_t event, const action_instance_t* other)
{
	if (space != other->space)
		return space < other->space;
	if (address != other->address)
		return address < other->address;
	return event < other->event;
}

const char*
device_script_make(device_t* dev, action_instance_t* inst, const machine_def_t* body)
{
	if (dev == NULL ||
	    inst == NULL ||
	    body == NULL)
		return "a compiled body needs a device, an instance and a definition";
	inst->var_count = body->var_count;
	inst->top_count = body->states[0].on_tick_count;
	inst->statement_count = body->statement_count;
	inst->node_count = body->node_count;
	inst->statements = ARENA_PUSH_ARRAY(dev->arena, machine_stmt_t, body->statement_count + 1u);
	inst->nodes = ARENA_PUSH_ARRAY(dev->arena, expr_node_t, body->node_count + 1u);
	inst->defs = ARENA_PUSH_ARRAY(dev->arena, machine_var_def_t, body->var_count + 1u);
	inst->vars = ARENA_PUSH_ARRAY(dev->arena, val_t, body->var_count + 1u);
	if (!inst->statements ||
	    !inst->nodes ||
	    !inst->defs ||
	    !inst->vars)
		return "out of memory while storing compiled statements";
	memcpy(inst->statements, body->statements, body->statement_count * sizeof(machine_stmt_t));
	memcpy(inst->nodes, body->nodes, body->node_count * sizeof(expr_node_t));
	memcpy(inst->defs, body->vars, body->var_count * sizeof(machine_var_def_t));
	return NULL;
}

const char*
device_add_action(device_t* dev, space_kind_t space, u32 address, action_event_t event,
		  const char* name, u16 param_count, const machine_def_t* body)
{
	action_system_t*	sys = NULL;
	action_instance_t*	inst = NULL;
	u16			pos = 0;
	const char*		error = NULL;

	if (!dev ||
	    !dev->arena ||
	    !body)
		return "device has no storage for point actions";
	if (!dev->actions)
	{
		dev->actions = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, action_system_t, 1,
							_Alignof(action_system_t));
		if (!dev->actions)
			return "out of memory while creating action storage";
	}
	sys = dev->actions;
	if (sys->count >= ACTION_MAX_INSTANCES)
		return "too many point actions on one device (max 256)";
	while (pos < sys->count &&
	       !before(space, address, event, &sys->items[pos]))
	{
		if (sys->items[pos].space == space &&
		    sys->items[pos].address == address &&
		    sys->items[pos].event == event)
			return "the point already has this action";
		pos++;
	}
	memmove(&sys->items[pos + 1], &sys->items[pos],
		(size_t)(sys->count - pos) * sizeof(sys->items[0]));
	sys->count++;

	inst = &sys->items[pos];
	memset(inst, 0, sizeof(*inst));
	inst->space = space;
	inst->address = address;
	inst->event = event;
	snprintf(inst->name, sizeof(inst->name), "%s", name ? name : "");
	inst->param_count = param_count;
	inst->fault = NULL;
	error = device_script_make(dev, inst, body);
	if (error)
	{
		memmove(&sys->items[pos], &sys->items[pos + 1],
			(size_t)(sys->count - pos - 1) * sizeof(sys->items[0]));
		sys->count--;
		return error;
	}
	for (u16 i = 0; i < inst->var_count; i++)
		inst->vars[i] = inst->defs[i].initial;
	return NULL;
}

/** @brief The first set! or remote-read point target of `inst` that a machine drives, or NULL. */
static const machine_stmt_t*
machine_driven_target(const device_t* dev, const action_instance_t* inst)
{
	for (u16 s = 0; s < inst->statement_count; s++)
	{
		const machine_stmt_t* stmt = &inst->statements[s];
		u32 index = 0;

		if ((stmt->kind != STMT_SET && stmt->kind != STMT_REMOTE_READ) ||
		    stmt->target_kind != TARGET_POINT)
			continue;
		index = device_find_point(dev, (space_kind_t)stmt->space, stmt->address);
		if (index != DEVICE_MAX_POINTS &&
		    dev->points[index].kind != POINT_MACHINE)
			continue;
		return stmt;
	}
	return NULL;
}

const char*
device_finalize_actions(const device_t* dev)
{
	if (!dev)
		return NULL;
	if (dev->actions)
	{
		for (u16 a = 0; a < dev->actions->count; a++)
		{
			const action_instance_t* inst = &dev->actions->items[a];
			const machine_stmt_t* stmt = machine_driven_target(dev, inst);

			if (!stmt)
				continue;
			snprintf(error_text, sizeof(error_text),
				 "%s %u %s: set! target %s %u is driven by a machine",
				 space_name(inst->space), inst->address, ACTION_EVENT_NAMES[inst->event],
				 space_name((space_kind_t)stmt->space), stmt->address);
			return error_text;
		}
	}
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		const fault_custom_t* fault = &dev->custom_faults.faults[i];
		const action_fault_script_t* script = fault->user;

		if (fault->fn != fault_script_run)
			continue;
		for (u32 b = 0; b < 2; b++)
		{
			const action_instance_t* inst = b == 0 ? &script->run : &script->other;
			const machine_stmt_t* stmt = b == 1 && !script->has_other ? NULL
						     : machine_driven_target(dev, inst);

			if (!stmt)
				continue;
			snprintf(error_text, sizeof(error_text),
				 "custom fault '%s' %s: set! target %s %u is driven by a machine",
				 script->name, b == 0 ? "do" : "else",
				 space_name((space_kind_t)stmt->space), stmt->address);
			return error_text;
		}
	}
	for (u32 f = 0; f < dev->function_count; f++)
	{
		for (u32 c = 0; c < dev->functions[f].case_count; c++)
		{
			const action_instance_t* inst = dev->functions[f].cases[c].script;
			const machine_stmt_t* stmt = inst ? machine_driven_target(dev, inst) : NULL;

			if (!stmt)
				continue;
			snprintf(error_text, sizeof(error_text),
				 "function '%s' case %u: set! target %s %u is driven by a machine",
				 dev->functions[f].name, c + 1u, space_name((space_kind_t)stmt->space),
				 stmt->address);
			return error_text;
		}
	}
	return NULL;
}

static bool
run_instance(device_t* dev, action_instance_t* inst)
{
	expr_ctx_t ctx = {
		.dev = dev,
		.vars = inst->vars,
		.now_ms = dev->now_ms,
		.elapsed_ms = inst->ran && dev->now_ms > inst->last_ms ? dev->now_ms - inst->last_ms : 0,
		.budget = MACHINE_EVAL_BUDGET,
	};
	bool ok = machine_exec_statements(dev, inst->statements, inst->nodes, 0, inst->top_count,
					  &ctx, true, 0);

	inst->last_ms = dev->now_ms;
	inst->ran = true;
	if (!ok)
	{
		expr_failure_t why = ctx.failure == EXPR_FAIL_NONE ? EXPR_FAIL_TYPE : ctx.failure;
		u8 bit = (u8)(1u << (u8)why);

		if ((inst->warned & bit) == 0)
		{
			inst->warned |= bit;
			if (inst->fault)
				LOG_WARN("device unit %u, custom fault '%s' %s: %s", dev->unit_id,
					 inst->fault, inst->fault_else ? "else" : "do",
					 expr_failure_text(why));
			else
				LOG_WARN("device unit %u, %s %u %s%s%s%s: %s", dev->unit_id,
				 space_name(inst->space), inst->address, ACTION_EVENT_NAMES[inst->event],
				 inst->name[0] ? " (action '" : "", inst->name,
				 inst->name[0] ? "')" : "", expr_failure_text(why));
		}
	}
	return ok;
}

static bool
fault_script_run(void* user, device_t* dev, const fault_target_t* target,
		 const fault_request_t* request, bool fired)
{
	action_fault_script_t* script = user;

	(void)target;
	(void)request;
	if (script == NULL ||
	    dev == NULL)
		return false;
	if (fired)
		return run_instance(dev, &script->run);
	return !script->has_other || run_instance(dev, &script->other);
}

bool
device_function_script_run(device_t* dev, action_instance_t* script)
{
	return script == NULL ||
	       run_instance(dev, script);
}

/* True if one compiled body (statements and expression nodes) names the remote `index`. */
static bool
body_uses_remote(const machine_stmt_t* statements, u16 statement_count, const expr_node_t* nodes,
		 u16 node_count, u8 index)
{
	for (u16 i = 0; i < statement_count; i++)
	{
		if ((statements[i].kind == STMT_REMOTE_READ || statements[i].kind == STMT_REMOTE_WRITE) &&
		    statements[i].remote == index)
			return true;
	}
	for (u16 i = 0; i < node_count; i++)
	{
		if ((nodes[i].kind == EXPR_REMOTE_OK || nodes[i].kind == EXPR_REMOTE_AGE_MS) &&
		    nodes[i].address == index)
			return true;
	}
	return false;
}

static inline bool
instance_uses_remote(const action_instance_t* inst, u8 index)
{
	return body_uses_remote(inst->statements, inst->statement_count, inst->nodes, inst->node_count, index);
}

bool
device_uses_remote(const device_t* dev, u8 index)
{
	if (dev->gateway &&
	    dev->gateway_remote == index)
		return true;
	for (u16 m = 0; dev->machines && m < dev->machines->count; m++)
	{
		const machine_def_t*	def = &dev->machines->defs[m];

		if (body_uses_remote(def->statements, def->statement_count, def->nodes, def->node_count, index))
			return true;
	}
	for (u16 a = 0; dev->actions && a < dev->actions->count; a++)
	{
		if (instance_uses_remote(&dev->actions->items[a], index))
			return true;
	}
	for (u32 f = 0; f < dev->function_count; f++)
	{
		for (u32 c = 0; c < dev->functions[f].case_count; c++)
		{
			const action_instance_t* inst = dev->functions[f].cases[c].script;

			if (inst &&
			    instance_uses_remote(inst, index))
				return true;
		}
	}
	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		const fault_custom_t*		fault  = &dev->custom_faults.faults[i];
		const action_fault_script_t*	script = fault->user;

		if (fault->fn == fault_script_run &&
		    (instance_uses_remote(&script->run, index) ||
		     (script->has_other && instance_uses_remote(&script->other, index))))
			return true;
	}
	return false;
}

const char*
device_install_fault_script(device_t* dev, fault_custom_t* fault, const action_instance_t* run,
			    const action_instance_t* other)
{
	action_fault_script_t* script;

	if (dev == NULL ||
	    fault == NULL ||
	    run == NULL)
		return "a custom fault script needs a device, a fault and a body";
	script = ARENA_PUSH_ARRAY_ALIGNED(dev->arena, action_fault_script_t, 1,
					  _Alignof(action_fault_script_t));
	if (!script)
		return "out of memory while storing a custom fault";
	snprintf(script->name, sizeof(script->name), "%s", fault->name);
	script->run = *run;
	script->run.fault = script->name;
	if (other)
	{
		script->other = *other;
		script->other.fault = script->name;
		script->other.fault_else = true;
		script->has_other = true;
	}
	fault->fn = fault_script_run;
	fault->user = script;
	if (!device_install_custom_fault(dev, fault))
		return "cannot install the custom fault";
	return NULL;
}

static bool
run_overlapping(device_t* dev, action_event_t event, const device_access_t* access)
{
	action_system_t* sys = dev ? dev->actions : NULL;
	u64		end = (u64)access->address + access->count;
	u16		last_owner = 0;
	bool		ok = true;

	if (!dev ||
	    access->count == 0 ||
	    access->space >= SPACE_COUNT)
		return true;
	/* Points are contiguous in the owner table, so walking the range ascending visits them
	 * in address order: callback first, then the actions attached to the same point. */
	for (u32 a = access->address; a < end; a++)
	{
		u16		owner = dev->spaces[access->space].owner[a];
		point_t*	point = NULL;
		device_point_fn	callback = NULL;
		void*		user = NULL;

		if (owner == last_owner)
			continue;
		last_owner = owner;
		if (owner == 0)
			continue;
		point = &dev->points[owner - 1];
		callback = event == ACTION_ON_READ ? point->on_read : point->on_write;
		user     = event == ACTION_ON_READ ? point->on_read_user : point->on_write_user;
		if (callback)
			callback(user, dev, access);
		if (!sys)
			continue;
		for (u16 i = 0; i < sys->count; i++)
		{
			action_instance_t* inst = &sys->items[i];

			if (inst->space != access->space ||
			    inst->event != event ||
			    inst->address != point->address)
				continue;
			/* Every overlapping action runs even after a failure; the request still fails. */
			if (!run_instance(dev, inst))
				ok = false;
		}
	}
	return ok;
}

bool
device_actions_on_read(device_t* dev, const device_access_t* access)
{
	return run_overlapping(dev, ACTION_ON_READ, access);
}

bool
device_actions_on_write(device_t* dev, const device_access_t* access)
{
	return run_overlapping(dev, ACTION_ON_WRITE, access);
}

void
device_actions_restart(device_t* dev)
{
	if (!dev || !dev->actions)
		return;
	for (u16 i = 0; i < dev->actions->count; i++)
	{
		action_instance_t* inst = &dev->actions->items[i];

		for (u16 v = inst->param_count; v < inst->var_count; v++)
			inst->vars[v] = inst->defs[v].initial;
		inst->ran = false;
		inst->last_ms = 0;
		inst->warned = 0;
	}
}

const action_instance_t*
device_action_at(const device_t* dev, u32 index)
{
	if (!dev ||
	    !dev->actions ||
	    index >= dev->actions->count)
		return NULL;
	return &dev->actions->items[index];
}

static val_t*
find_param(const device_t* dev, space_kind_t space, u32 address, action_event_t event,
	   const char* name)
{
	if (!dev ||
	    !dev->actions ||
	    !name)
		return NULL;
	for (u16 i = 0; i < dev->actions->count; i++)
	{
		action_instance_t* inst = &dev->actions->items[i];

		if (inst->space != space ||
		    inst->address != address ||
		    inst->event != event)
			continue;
		for (u16 p = 0; p < inst->param_count; p++)
		{
			if (strcmp(inst->defs[p].name, name) == 0)
				return &inst->vars[p];
		}
		return NULL;
	}
	return NULL;
}

bool
device_action_param_get(const device_t* dev, space_kind_t space, u32 address,
			action_event_t event, const char* name, val_t* out)
{
	const val_t* value = find_param(dev, space, address, event, name);

	if (!value || !out)
		return false;
	*out = *value;
	return true;
}

bool
device_action_param_set(device_t* dev, space_kind_t space, u32 address,
			action_event_t event, const char* name, const val_t* in)
{
	val_t* value = find_param(dev, space, address, event, name);

	if (!value ||
	    !in ||
	    in->type != value->type)
		return false;
	*value = *in;
	return true;
}

bool
fault_custom_is_script(const fault_custom_t* fault)
{
	return fault->fn == fault_script_run;
}
