/**
 * @file
 * @brief Compiles the script text of an elk_options_t with the compiler the config loader uses.
 */
#include "config/config_scripts.h"
#include "config/config_device.h"
#include "config/config_machine.h"
#include "vlib/macros.h"
#include <stdio.h>
#include <string.h>

/** @brief Reads `text`, which must hold exactly one form, and (with `head`) that form must start with it. */
static bool
read_one(form_ctx_t* ctx, const char* text, const char* what, const char* head, s7_pointer* form)
{
	s7_pointer	forms = NULL;
	const char*	found;

	if (!config_read_forms(ctx, text, &forms))
		return false;
	if (!s7_is_pair(forms) ||
	    !s7_is_null(ctx->sc, s7_cdr(forms)))
		return form_fail_line(ctx, 0, "%s must be exactly one form", what);
	*form = s7_car(forms);
	found = form_head_name(*form);
	if (head &&
	    (!found || strcmp(found, head) != 0))
		return form_fail_line(ctx, 0, "%s must be a (%s ...) form", what, head);
	return true;
}

/** @brief Checks a point action against its point, as the config reader does, and queues it. */
static bool
queue_action(form_ctx_t* ctx, const script_set_t* set, const script_action_t* a)
{
	device_t*	dev = set->dev;
	const point_t*	point;
	u32		index;
	char		text[1024];
	s7_pointer	form = NULL;
	int		n;

	if (!a->point || !a->body)
		return form_fail_line(ctx, 0, "a point action needs a point and a body");
	index = device_find_point_named(dev, a->point);
	if (index == DEVICE_MAX_POINTS)
		return form_fail_line(ctx, 0, "point '%s' is not a point of device '%s'", a->point, dev->name);
	point = &dev->points[index];
	if (point->space == SPACE_NONE)
		return form_fail_line(ctx, 0, "point '%s': %s needs a Modbus id", a->point, ACTION_EVENT_NAMES[a->event]);
	if (point->type == VT_STRING)
		return form_fail_line(ctx, 0, "point '%s': %s is not valid on a string point", a->point,
				      ACTION_EVENT_NAMES[a->event]);
	if (a->event == ACTION_ON_WRITE &&
	    ((point->space != SPACE_COIL && point->space != SPACE_HOLDING) ||
	     point->read_only))
		return form_fail_line(ctx, 0, "point '%s': on-write is only valid on a writable point", a->point);
	n = snprintf(text, sizeof(text), "(%s %s)", ACTION_EVENT_NAMES[a->event], a->body);
	if (n < 0 || (size_t)n >= sizeof(text))
		return form_fail_line(ctx, 0, "point '%s': the %s body is too long", a->point,
				      ACTION_EVENT_NAMES[a->event]);
	if (!read_one(ctx, text, "a point action body", ACTION_EVENT_NAMES[a->event], &form))
		return false;
	if (!s7_is_pair(s7_cdr(form)))
		return form_fail_line(ctx, 0, "point '%s': %s needs a body", a->point, ACTION_EVENT_NAMES[a->event]);
	return config_action_defer(ctx, point->space, point->address, point->name, a->event, form);
}

/** @brief Starts the reader and names the remotes a statement may use; false with ctx->err set when it cannot. */
static bool
script_open(form_ctx_t* ctx, arena_t* scratch, const char (*remotes)[REMOTE_NAME_MAX], u32 remote_count,
	    u8 remote_mqtt)
{
	*ctx = (form_ctx_t){ .sc = NULL, .scratch = scratch, .machine_state = NULL, .source = NULL,
			     .remote_count = remote_count, .remote_mqtt = remote_mqtt };
	for (u32 i = 0; i < remote_count && i < REMOTE_MAX; i++)
		memcpy(ctx->remote_names[i], remotes[i], REMOTE_NAME_MAX);
	if (!(ctx->sc = s7_init()))
		return form_fail(ctx, "cannot start the Scheme reader");
	return true;
}

/** @brief Leaves the message of a failed run in `error` and releases the reader. */
static bool
script_close(form_ctx_t* ctx, bool ok, char* error, size_t error_size)
{
	if (!ok)
		snprintf(error, error_size, "%s", ctx->err[0] ? ctx->err : "cannot compile the scripts");
	if (ctx->sc)
		s7_free(ctx->sc);
	return ok;
}

bool
config_scripts_apply(arena_t* scratch, const char* const* defines, u32 define_count,
		     const char (*remotes)[REMOTE_NAME_MAX], u32 remote_count, u8 remote_mqtt,
		     const script_set_t* set, char* error, size_t error_size)
{
	form_ctx_t	ctx;
	device_t*	dev = set->dev;
	bool		ok  = false;

	if (!script_open(&ctx, scratch, remotes, remote_count, remote_mqtt))
		goto done;
	if (dev->gateway &&
	    set->machine_count > 0)
	{
		form_fail_line(&ctx, 0, "device '%s': a gateway device forwards everything, so it cannot also have machines",
			       dev->name);
		goto done;
	}
	for (u32 i = 0; i < define_count; i++)
	{
		s7_pointer	form = NULL;

		if (!defines[i] ||
		    !read_one(&ctx, defines[i], "a defined action", "define-action", &form) ||
		    !config_action_define(&ctx, form))
		{
			if (!defines[i])
				form_fail_line(&ctx, 0, "a defined action is NULL");
			goto done;
		}
	}
	for (u32 i = 0; i < set->machine_count; i++)
	{
		s7_pointer	form = NULL;

		if (!set->machines[i])
		{
			form_fail_line(&ctx, 0, "a machine is NULL");
			goto done;
		}
		if (!read_one(&ctx, set->machines[i], "a machine", "machine", &form) ||
		    !config_machine_add(&ctx, form, dev))
			goto done;
	}
	for (u32 i = 0; i < set->action_count; i++)
	{
		if (!queue_action(&ctx, set, &set->actions[i]))
			goto done;
	}
	if (!config_machine_check_points(&ctx, dev) ||
	    !config_action_compile(&ctx, dev))
		goto done;
	device_seed_machines(dev, set->seed);
	ok = config_machine_finalize(&ctx, dev) &&
	     config_action_finalize(&ctx, dev);

done:
	return script_close(&ctx, ok, error, error_size);
}

bool
config_script_function(arena_t* scratch, const char (*remotes)[REMOTE_NAME_MAX], u32 remote_count,
		       u8 remote_mqtt, device_t* dev, const char* name, u8 code, const char* topic, const char* cases,
		       char* error, size_t error_size)
{
	form_ctx_t	ctx;
	s7_pointer	form = NULL;
	char*		text;
	size_t		size;
	char		modbus[24] = "";
	bool		ok = false;

	if (!script_open(&ctx, scratch, remotes, remote_count, remote_mqtt))
		goto done;
	if (dev->gateway)
	{
		form_fail_line(&ctx, 0, "device '%s' is a gateway, it has no functions", dev->name);
		goto done;
	}
	/* The topic was checked by the caller: it holds no quote or backslash. */
	topic = topic ? topic : "";
	size  = strlen(cases) + strlen(name) + strlen(topic) + 96;
	if (code)
		snprintf(modbus, sizeof(modbus), "(modbus %u)", code);
	text = ARENA_PUSH_ARRAY(scratch, char, size);
	if (!text)
	{
		form_fail_line(&ctx, 0, "out of memory reading the function cases");
		goto done;
	}
	snprintf(text, size, "(function \"%s\" (id %s%s%s%s) %s)", name, modbus, topic[0] ? " (mqtt \"" : "", topic,
		 topic[0] ? "\")" : "", cases);
	ok = read_one(&ctx, text, "the function", "function", &form) &&
	     config_device_item(&ctx, form, dev) &&
	     config_action_compile(&ctx, dev) &&
	     config_action_finalize(&ctx, dev);

done:
	return script_close(&ctx, ok, error, error_size);
}

bool
config_script_fault(arena_t* scratch, const char (*remotes)[REMOTE_NAME_MAX], u32 remote_count,
		    u8 remote_mqtt, device_t* dev, const fault_custom_t* fault, const char* run,
		    const char* other, char* error, size_t error_size)
{
	form_ctx_t	ctx;
	s7_pointer	run_forms = NULL;
	s7_pointer	other_forms = NULL;
	bool		ok = false;

	if (!script_open(&ctx, scratch, remotes, remote_count, remote_mqtt))
		goto done;
	if (!config_read_forms(&ctx, run, &run_forms))
		goto done;
	if (!s7_is_pair(run_forms))
	{
		form_fail_line(&ctx, 0, "custom fault '%s': the script needs at least one statement", fault->name);
		goto done;
	}
	if (other &&
	    !config_read_forms(&ctx, other, &other_forms))
		goto done;
	if (other &&
	    !s7_is_pair(other_forms))
	{
		form_fail_line(&ctx, 0, "custom fault '%s': the else script needs at least one statement", fault->name);
		goto done;
	}
	ok = config_fault_defer(&ctx, s7_car(run_forms), fault, run_forms, other ? other_forms : NULL) &&
	     config_action_compile(&ctx, dev) &&
	     config_action_finalize(&ctx, dev);

done:
	return script_close(&ctx, ok, error, error_size);
}
