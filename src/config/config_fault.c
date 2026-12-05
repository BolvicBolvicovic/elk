/**
 * @file
 * @brief Parses (fault ...) forms and their schedules.
 */
#include "config/config_fault.h"
#include "vlib/macros.h"
#include <stddef.h>
#include <stdio.h>
#include <string.h>

/**
 * @brief Parses (schedule (step (after-ms N) (count N)) ...) into `fault`.
 *
 * The stable schedule_id lets the runtime notice when the active definition changed.
 */
static bool
parse_fault_schedule(form_ctx_t* ctx, s7_pointer form, fault_t* fault)
{
	static const char* const keys[] = { "after-ms", "count" };
	s7_pointer		 p     = s7_cdr(form);
	u32			 count = 0;

	for (; s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer	step = s7_car(p);
		s7_pointer	options;
		const char*	head = form_head_name(step);
		s64		after_ms = 0;
		s64		times    = 0;

		if (!head || strcmp(head, "step") != 0)
			return form_fail(ctx, "%s: expected (step (after-ms N) (count N))",
					 form_text(ctx, step));
		if (count >= FAULT_MAX_SCHEDULE_STEPS)
			return form_fail(ctx, "fault: schedule has more than %d steps",
					 (int)FAULT_MAX_SCHEDULE_STEPS);

		options = s7_cdr(step);
		if (!form_check_keys(ctx, options, keys, ARRAY_COUNT(keys), "schedule step"))
			return false;
		if (!form_need(ctx, options, "after-ms", "schedule step") ||
		    !form_need(ctx, options, "count", "schedule step"))
			return false;
		if (!form_opt_int(ctx, options, "after-ms", 0, 86400000, &after_ms) ||
		    !form_opt_int(ctx, options, "count", 1, 1000000, &times))
			return false;

		fault->schedule[count] = (fault_schedule_step_t){
			.after_ms = (u32)after_ms,
			.count    = (u32)times,
		};
		count++;
	}

	if (!s7_is_null(ctx->sc, p))
		return form_fail(ctx, "fault: malformed schedule step list");
	if (count == 0)
		return form_fail(ctx, "%s: schedule needs at least one (step ...)", form_text(ctx, form));

	fault->schedule_count = (u8)count;
	fault->schedule_id    = fault_schedule_hash(fault);
	return true;
}

/** @brief The kind keywords of the config: the built-in kinds, then "custom". */
enum { KIND_CUSTOM = FAULT_KIND_COUNT };

/** @brief Reads the integers after the head of `form`, between `min` and `max`, into `out`. */
static bool
parse_int_args(form_ctx_t* ctx, s7_pointer form, u32 max_count, s64 min, s64 max, s64* out, u32* count)
{
	u32 n = 0;

	for (s7_pointer p = s7_cdr(form); s7_is_pair(p); p = s7_cdr(p))
	{
		s7_pointer value = s7_car(p);

		if (n >= max_count)
			return form_fail(ctx, "%s: at most %u values", form_text(ctx, form), max_count);
		if (!s7_is_integer(value))
			return form_fail(ctx, "%s: expected whole numbers", form_text(ctx, form));
		if (s7_integer(value) < min || s7_integer(value) > max)
			return form_fail(ctx, "%s: values must be between %lld and %lld",
					 form_text(ctx, form), (long long)min, (long long)max);
		out[n++] = (s64)s7_integer(value);
	}
	*count = n;
	return true;
}

/** @brief Parses (effect NAME [ARGS]) into `effect`. */
static bool
parse_custom_effect(form_ctx_t* ctx, s7_pointer form, fault_effect_t* effect)
{
	static const u32 arity[FAULT_EFFECT_COUNT] = {
		[FAULT_EFFECT_STALE]	 = 0,
		[FAULT_EFFECT_SWAP]	 = 2,
		[FAULT_EFFECT_SET]	 = 2,
		[FAULT_EFFECT_DROP]	 = 0,
		[FAULT_EFFECT_DELAY_MS]	 = 1,
		[FAULT_EFFECT_EXCEPTION] = 1,
	};
	char		list[256]  = "";
	s7_pointer	name       = s7_is_pair(s7_cdr(form)) ? s7_cadr(form) : s7_nil(ctx->sc);
	s64		args[2]    = { 0 };
	u32		argc       = 0;
	u32		kind       = 0;
	u32		used       = 0;

	for (u32 i = 0; i < FAULT_EFFECT_COUNT; i++)
		used += (u32)snprintf(list + used, sizeof(list) - used, "%s%s", used ? ", " : "",
				      FAULT_EFFECT_NAMES[i]);
	if (!s7_is_symbol(name))
		return form_fail(ctx, "%s: expected (effect NAME ...) with NAME one of: %s",
				 form_text(ctx, form), list);
	for (; kind < FAULT_EFFECT_COUNT; kind++)
	{
		if (strcmp(s7_symbol_name(name), FAULT_EFFECT_NAMES[kind]) == 0)
			break;
	}
	if (kind == FAULT_EFFECT_COUNT)
		return form_fail(ctx, "%s: unknown effect '%s'. Allowed: %s", form_text(ctx, form),
				 s7_symbol_name(name), list);
	if (!parse_int_args(ctx, s7_cdr(form), 2, 0, 4294967295LL, args, &argc))
		return false;
	if (argc != arity[kind])
		return form_fail(ctx, "%s: effect %s takes %u value%s", form_text(ctx, form),
				 FAULT_EFFECT_NAMES[kind], arity[kind], arity[kind] == 1 ? "" : "s");
	*effect = (fault_effect_t){ .kind = (fault_effect_kind_t)kind, .a = (u32)args[0], .b = (u32)args[1] };
	return true;
}

/** @brief Parses the options of (fault (kind custom) ...) and installs the result on `dev`. */
static bool
parse_custom_fault(form_ctx_t* ctx, s7_pointer item, s7_pointer options, device_t* dev)
{
	static const char* const keys[] = { "kind", "name", "percent", "schedule", "every", "fire",
					    "function-codes", "address", "effect" };
	static const char* const builtin_only[] = { "delay-ms", "code", "mode" };
	fault_custom_t	fault	    = fault_custom_defaults();
	fault_t		sched	    = { 0 };
	const char*	name	    = NULL;
	const char*	problem	    = NULL;
	s64		vals[FAULT_MAX_FCS + 2];
	u32		n	    = 0;
	s64		number	    = 0;
	s7_pointer	found;

	if (!dev)
		return form_fail(ctx, "%s: custom faults are only valid in a device", form_text(ctx, item));
	for (u32 i = 0; i < ARRAY_COUNT(builtin_only); i++)
	{
		s7_pointer key = form_find(ctx, options, builtin_only[i]);

		if (!form_is_absent(ctx, key))
			return form_fail(ctx, "%s: %s is not valid for kind custom; write the change as an (effect ...)",
					 form_text(ctx, key), builtin_only[i]);
	}
	if (!form_check_keys_repeat(ctx, options, keys, ARRAY_COUNT(keys), "fault", "effect") ||
	    !form_need(ctx, options, "name", "fault with kind custom") ||
	    !form_opt_string(ctx, options, "name", &name))
		return false;
	if (strlen(name) >= FAULT_CUSTOM_NAME_MAX)
		return form_fail(ctx, "%s: custom fault name must be at most 31 characters",
				 form_text(ctx, form_find(ctx, options, "name")));
	snprintf(fault.name, sizeof(fault.name), "%s", name);

	for (u32 i = 0; i < dev->custom_faults.count; i++)
	{
		if (strcmp(dev->custom_faults.faults[i].name, name) == 0)
			return form_fail(ctx, "%s: device already has a custom fault named '%s'",
					 form_text(ctx, item), name);
	}
	if (dev->custom_faults.count >= FAULT_MAX_CUSTOM)
		return form_fail(ctx, "%s: a device can have at most %d custom faults",
				 form_text(ctx, item), (int)FAULT_MAX_CUSTOM);

	found = form_find(ctx, options, "schedule");
	if (!form_is_absent(ctx, found))
	{
		if (!form_is_absent(ctx, form_find(ctx, options, "percent")))
			return form_fail(ctx, "%s: percent cannot be combined with schedule",
					 form_text(ctx, form_find(ctx, options, "percent")));
		if (!form_is_absent(ctx, form_find(ctx, options, "every")))
			return form_fail(ctx, "%s: every cannot be combined with schedule", form_text(ctx, found));
		if (!parse_fault_schedule(ctx, found, &sched))
			return false;
		fault.schedule_count = sched.schedule_count;
		memcpy(fault.schedule, sched.schedule, sizeof(fault.schedule));
	}
	found = form_find(ctx, options, "every");
	if (!form_is_absent(ctx, found))
	{
		if (!form_is_absent(ctx, form_find(ctx, options, "percent")))
			return form_fail(ctx, "%s: percent cannot be combined with every",
					 form_text(ctx, form_find(ctx, options, "percent")));
		if (!form_get_int(ctx, found, FAULT_MIN_EVERY, FAULT_MAX_EVERY, &number))
			return false;
		fault.every = (u32)number;
	}
	else if (!form_is_absent(ctx, form_find(ctx, options, "fire")))
	{
		return form_fail(ctx, "%s: fire needs (every N)", form_text(ctx, form_find(ctx, options, "fire")));
	}
	if (!form_opt_int(ctx, options, "fire", 1, FAULT_MAX_EVERY - 1, &number))
		return false;
	if (fault.every != 0 && !form_is_absent(ctx, form_find(ctx, options, "fire")))
		fault.fire = (u32)number;
	if (!form_opt_int(ctx, options, "percent", 0, 100, &number))
		return false;
	if (!form_is_absent(ctx, form_find(ctx, options, "percent")))
		fault.percent = (u32)number;

	found = form_find(ctx, options, "function-codes");
	if (!form_is_absent(ctx, found))
	{
		if (!parse_int_args(ctx, found, FAULT_MAX_FCS, 1, 127, vals, &n))
			return false;
		if (n == 0)
			return form_fail(ctx, "%s: needs at least one function code", form_text(ctx, found));
		for (u32 i = 0; i < n; i++)
			fault.fcs[i] = (u8)vals[i];
		fault.fc_count = (u8)n;
	}
	found = form_find(ctx, options, "address");
	if (!form_is_absent(ctx, found))
	{
		if (!parse_int_args(ctx, found, 2, 0, 65535, vals, &n))
			return false;
		if (n != 2)
			return form_fail(ctx, "%s: expected (address FIRST LAST)", form_text(ctx, found));
		fault.address_filter = true;
		fault.address_first  = (u16)vals[0];
		fault.address_last   = (u16)vals[1];
	}

	for (s7_pointer p = options; s7_is_pair(p); p = s7_cdr(p))
	{
		const char* head = form_head_name(s7_car(p));

		if (!head || strcmp(head, "effect") != 0)
			continue;
		if (fault.effect_count >= FAULT_MAX_EFFECTS)
			return form_fail(ctx, "%s: a custom fault can have at most %d effects",
					 form_text(ctx, item), (int)FAULT_MAX_EFFECTS);
		if (!parse_custom_effect(ctx, s7_car(p), &fault.effects[fault.effect_count++]))
			return false;
	}

	problem = fault_custom_check(&fault);
	if (problem)
		return form_fail(ctx, "%s: %s", form_text(ctx, item), problem);
	if (!device_install_custom_fault(dev, &fault))
		return form_fail(ctx, "%s: cannot install the custom fault (out of memory)", form_text(ctx, item));
	return true;
}

bool
config_parse_fault(form_ctx_t* ctx, s7_pointer item, fault_set_t* set, device_t* dev, const char* owner)
{
	static const char* const keys[] = { "kind", "delay-ms", "code", "percent", "mode", "schedule",
					    "name", "every", "fire", "function-codes", "address", "effect" };
	static const char* const kind_names[] = {
		[FAULT_DELAY]		= "delay",
		[FAULT_DROP]		= "drop",
		[FAULT_EXCEPTION]	= "exception",
		[FAULT_CORRUPT]		= "corrupt",
		[FAULT_DISCONNECT]	= "disconnect",
		[FAULT_RESTART]		= "restart",
		[FAULT_SENSOR_DISCONNECT] = "sensor-disconnect",
		[KIND_CUSTOM]		= "custom",
	};
	s7_pointer	options       = s7_cdr(item);
	s7_pointer	delay_f       = NULL;
	s7_pointer	code_f        = NULL;
	s7_pointer	mode_f        = NULL;
	s7_pointer	percent_f     = NULL;
	s7_pointer	schedule_f    = NULL;
	u32		kind          = 0;
	u32		corrupt_mode  = FAULT_CORRUPT_PDU;
	fault_t*	fault         = NULL;
	s64		delay         = 0;
	s64		code          = 0;
	s64		percent       = 100;

	if (!form_need(ctx, options, "kind", "fault"))
		return false;
	if (!form_opt_choice(ctx, options, "kind", kind_names, ARRAY_COUNT(kind_names), &kind))
		return false;
	if (kind == KIND_CUSTOM)
		return parse_custom_fault(ctx, item, options, dev);
	if (!form_check_keys_repeat(ctx, options, keys, ARRAY_COUNT(keys), "fault", "effect"))
		return false;
	for (u32 i = 6; i < ARRAY_COUNT(keys); i++)
	{
		s7_pointer custom_only = form_find(ctx, options, keys[i]);

		if (!form_is_absent(ctx, custom_only))
			return form_fail(ctx, "%s: %s is only valid for kind custom", form_text(ctx, custom_only),
					 keys[i]);
	}
	if ((set->present & FAULT_BIT(kind)) != 0)
		return form_fail(ctx, "%s: %s already has a (fault (kind %s) ...); only one is allowed per kind",
				 form_text(ctx, item), owner, FAULT_KIND_NAMES[kind]);

	delay_f    = form_find(ctx, options, "delay-ms");
	code_f     = form_find(ctx, options, "code");
	mode_f     = form_find(ctx, options, "mode");
	percent_f  = form_find(ctx, options, "percent");
	schedule_f = form_find(ctx, options, "schedule");
	if (kind == FAULT_DELAY && !form_need(ctx, options, "delay-ms", "fault with kind delay"))
		return false;
	if (kind != FAULT_DELAY && !form_is_absent(ctx, delay_f))
		return form_fail(ctx, "%s: delay-ms is only valid for kind delay", form_text(ctx, delay_f));
	if (kind == FAULT_EXCEPTION && !form_need(ctx, options, "code", "fault with kind exception"))
		return false;
	if (kind != FAULT_EXCEPTION && !form_is_absent(ctx, code_f))
		return form_fail(ctx, "%s: code is only valid for kind exception", form_text(ctx, code_f));
	if (kind == FAULT_CORRUPT)
	{
		if (!form_opt_choice(ctx, options, "mode", FAULT_CORRUPT_MODE_NAMES,
				     FAULT_CORRUPT_MODE_COUNT, &corrupt_mode))
			return false;
	}
	else if (!form_is_absent(ctx, mode_f))
	{
		return form_fail(ctx, "%s: mode is only valid for kind corrupt", form_text(ctx, mode_f));
	}
	if (!form_is_absent(ctx, schedule_f) && !form_is_absent(ctx, percent_f))
		return form_fail(ctx, "%s: percent cannot be combined with schedule",
				 form_text(ctx, percent_f));

	if (kind == FAULT_DELAY && !form_get_int(ctx, delay_f, FAULT_MIN_DELAY_MS, FAULT_MAX_DELAY_MS, &delay))
		return false;
	if (kind == FAULT_EXCEPTION)
	{
		if (!form_get_int(ctx, code_f, FAULT_MIN_EXCEPTION, FAULT_MAX_EXCEPTION, &code))
			return false;
		/* Standard codes 01-08, 0A, 0B; 09 is reserved. */
		if (code == 9)
			return form_fail(ctx, "%s: code 9 is reserved", form_text(ctx, code_f));
	}
	if (!form_opt_int(ctx, options, "percent", 0, 100, &percent))
		return false;

	fault = &set->by_kind[kind];
	*fault = (fault_t){
		.delay_ms       = (u32)delay,
		.exception_code = (u8)code,
		.percent        = (u32)percent,
		.corrupt_mode   = kind == FAULT_CORRUPT ? (fault_corrupt_mode_t)corrupt_mode
							: FAULT_CORRUPT_NONE,
	};
	if (!form_is_absent(ctx, schedule_f) && !parse_fault_schedule(ctx, schedule_f, fault))
		return false;
	set->present |= FAULT_BIT(kind);
	return true;
}
