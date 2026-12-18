/**
 * @file
 * @brief Compiles the script text of an elk_options_t with the compiler the config loader uses.
 */
#include "config/config_scripts.h"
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

bool
config_scripts_apply(arena_t* scratch, const char* const* defines, u32 define_count,
		     const char (*remotes)[REMOTE_NAME_MAX], u32 remote_count, u8 remote_mqtt,
		     const script_set_t* set, char* error, size_t error_size)
{
	form_ctx_t	ctx = { .sc = NULL, .scratch = scratch, .machine_state = NULL, .source = NULL,
			        .remote_count = remote_count, .remote_mqtt = remote_mqtt };
	device_t*	dev = set->dev;
	bool		ok  = false;

	for (u32 i = 0; i < remote_count && i < REMOTE_MAX; i++)
		memcpy(ctx.remote_names[i], remotes[i], REMOTE_NAME_MAX);
	if (!(ctx.sc = s7_init()))
	{
		form_fail(&ctx, "cannot start the Scheme reader");
		goto done;
	}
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
	if (!ok)
		snprintf(error, error_size, "%s", ctx.err[0] ? ctx.err : "cannot compile the scripts");
	if (ctx.sc)
		s7_free(ctx.sc);
	return ok;
}
