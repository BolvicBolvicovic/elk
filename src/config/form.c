/**
 * @file
 * @brief Readers for (key value) config forms with uniform error messages.
 */
#include "config/form.h"
#include "vlib/macros.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

static bool
form_vfail(form_ctx_t* ctx, s32 line, const char* fmt, va_list ap)
	__attribute__((format(printf, 3, 0)));

static bool
form_vfail(form_ctx_t* ctx, s32 line, const char* fmt, va_list ap)
{
	int	used = 0;

	if (ctx->source && line > 0)
		used = snprintf(ctx->err, sizeof(ctx->err), "%s:%d: ", ctx->source, line);
	else if (ctx->source)
		used = snprintf(ctx->err, sizeof(ctx->err), "%s: ", ctx->source);
	else if (line > 0)
		used = snprintf(ctx->err, sizeof(ctx->err), "line %d: ", line);
	if (used < 0 || (size_t)used >= sizeof(ctx->err))
		used = 0;
	vsnprintf(ctx->err + used, sizeof(ctx->err) - (size_t)used, fmt, ap);
	return false;
}

bool
form_fail(form_ctx_t* ctx, const char* fmt, ...)
{
	va_list	ap;

	va_start(ap, fmt);
	form_vfail(ctx, ctx->at ? s7_pair_line(ctx->at) : 0, fmt, ap);
	va_end(ap);
	return false;
}

bool
form_fail_line(form_ctx_t* ctx, s32 line, const char* fmt, ...)
{
	va_list	ap;

	va_start(ap, fmt);
	form_vfail(ctx, line, fmt, ap);
	va_end(ap);
	return false;
}

void
form_enter(form_ctx_t* ctx, s7_pointer form)
{
	if (s7_pair_line(form) > 0)
		ctx->at = form;
}

bool
form_fail_at(form_ctx_t* ctx, s7_pointer form, const char* fmt, ...)
{
	va_list	ap;

	form_enter(ctx, form);
	va_start(ap, fmt);
	form_vfail(ctx, ctx->at ? s7_pair_line(ctx->at) : 0, fmt, ap);
	va_end(ap);
	return false;
}

const char*
form_text(form_ctx_t* ctx, s7_pointer form)
{
	return s7_string(s7_object_to_string(ctx->sc, form, true));
}

/**
 * @brief Prints `form` in full, as a config writes it. Writes at most `cap` bytes (when `out` is not
 *        NULL) and returns the length the whole text takes.
 *
 * The printer of s7 stops a long list with `...`, which would lose the end of a machine, so lists
 * are walked here and only atoms (symbols, numbers, strings and booleans) are left to s7.
 */
static size_t
print_form(form_ctx_t* ctx, s7_pointer form, char* out, size_t cap)
{
	size_t	used = 0;

	if (!s7_is_pair(form))
	{
		const char*	text = form_text(ctx, form);
		size_t		len  = strlen(text);

		if (out && len <= cap)
			memcpy(out, text, len);
		return len;
	}
	if (out && cap > 0)
		out[0] = '(';
	used = 1;
	for (s7_pointer p = form; ; p = s7_cdr(p))
	{
		bool	last = !s7_is_pair(s7_cdr(p));

		used += print_form(ctx, s7_car(p), out && used < cap ? out + used : NULL, used < cap ? cap - used : 0);
		if (last)
		{
			if (!s7_is_null(ctx->sc, s7_cdr(p)))
			{
				/* An improper list: the tail follows a dot. */
				if (out && used + 3 <= cap)
					memcpy(out + used, " . ", 3);
				used += 3;
				used += print_form(ctx, s7_cdr(p), out && used < cap ? out + used : NULL, used < cap ? cap - used : 0);
			}
			break;
		}
		if (out && used < cap)
			out[used] = ' ';
		used++;
	}
	if (out && used < cap)
		out[used] = ')';
	return used + 1;
}

const char*
form_full_text(form_ctx_t* ctx, s7_pointer form)
{
	size_t	size = print_form(ctx, form, NULL, 0);
	char*	out = ARENA_PUSH_ARRAY(ctx->scratch, char, size + 1);

	if (!out)
	{
		form_fail(ctx, "out of memory keeping the text of a script");
		return NULL;
	}
	print_form(ctx, form, out, size);
	out[size] = '\0';
	return out;
}

const char*
form_list_text(form_ctx_t* ctx, s7_pointer list, const char* head)
{
	size_t	size = 0;
	char*	out;
	size_t	used = 0;

	for (s7_pointer p = list; s7_is_pair(p); p = s7_cdr(p))
	{
		const char*	name = form_head_name(s7_car(p));

		if (head && (!name || strcmp(name, head) != 0))
			continue;
		size += print_form(ctx, s7_car(p), NULL, 0) + 1;
	}
	out = ARENA_PUSH_ARRAY(ctx->scratch, char, size + 1);
	if (!out)
	{
		form_fail(ctx, "out of memory keeping the text of a script");
		return NULL;
	}
	for (s7_pointer p = list; s7_is_pair(p); p = s7_cdr(p))
	{
		const char*	name = form_head_name(s7_car(p));

		if (head && (!name || strcmp(name, head) != 0))
			continue;
		if (used > 0)
			out[used++] = ' ';
		used += print_form(ctx, s7_car(p), out + used, size - used);
	}
	out[used] = '\0';
	return out;
}

const char*
form_head_name(s7_pointer form)
{
	if (!s7_is_pair(form))
		return NULL;

	if (!s7_is_symbol(s7_car(form)))
		return NULL;

	return s7_symbol_name(s7_car(form));
}

s7_pointer
form_find(form_ctx_t* ctx, s7_pointer options, const char* key)
{
	for (s7_pointer p = options; s7_is_pair(p); p = s7_cdr(p))
	{
		const char*	head = form_head_name(s7_car(p));

		if (head && strcmp(head, key) == 0)
			return s7_car(p);
	}
	return s7_nil(ctx->sc);
}

bool
form_is_absent(form_ctx_t* ctx, s7_pointer found)
{
	return s7_is_null(ctx->sc, found);
}

static inline bool
key_is_allowed(const char* key, const char* const* allowed, u32 count)
{
	for (u32 i = 0; i < count; i++)
	{
		if (strcmp(key, allowed[i]) == 0)
			return true;
	}
	return false;
}

static u32
key_count(s7_pointer options, const char* key)
{
	u32	found = 0;

	for (s7_pointer p = options; s7_is_pair(p); p = s7_cdr(p))
	{
		const char*	head = form_head_name(s7_car(p));

		if (head && strcmp(head, key) == 0)
			found++;
	}
	return found;
}

/** @brief Writes the non-NULL `keys`, comma-separated (choice tables indexed by an enum may have holes). */
static void
join_keys(char* out, u32 out_size, const char* const* keys, u32 count)
{
	u32	used = 0;

	out[0] = '\0';
	for (u32 i = 0; i < count && used + 1 < out_size; i++)
	{
		if (keys[i])
			used += (u32)snprintf(out + used, out_size - used, "%s%s", used ? ", " : "", keys[i]);
	}
}

/**
 * @brief Keys that were renamed: the error names the new one instead of listing the allowed keys.
 *
 * `after` is set for keys that moved into the string right after the parent keyword
 * (`after` is that keyword); `name` for keys that became another (key ...); `into` for keys
 * that moved, unchanged, inside another (key ...).
 */
static const struct
{
	const char*	where;
	const char*	old;
	const char*	name;
	const char*	after;
	bool		symbol;	/**< the new key takes a bare name, not a string */
	const char*	into;
} RENAMED_KEYS[] = {
	{ "endpoint", "bind", "address", NULL, false, NULL },
	{ "http", "bind", "address", NULL, false, NULL },
	{ "remote", "host", "address", NULL, false, NULL },
	{ "endpoint", "id", NULL, "endpoint", false, NULL },
	{ "endpoint", "mode", "transport", NULL, true, NULL },
	{ "remote", "mode", "transport", NULL, true, NULL },
	{ "point", "modbus", NULL, NULL, false, "id" },
	{ "point", "mqtt", NULL, NULL, false, "id" },
};

/** @brief The one message for a key that moved into the string right after the parent keyword. */
bool
form_fail_moved(form_ctx_t* ctx, s7_pointer form, const char* where, const char* key,
		const char* after)
{
	return form_fail_at(ctx, form, "%s: %s was renamed; write the %s as a string right after (%s",
			    where, key, key, after);
}

static bool
check_keys_impl(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
		u32 count, const char* where, const char* repeatable,
		const char* const* flags, u32 flag_count)
{
	char		list[256];
	s7_pointer	p = options;

	for (; s7_is_pair(p); p = s7_cdr(p))
	{
		const char*	head = form_head_name(s7_car(p));

		if (!head)
		{
			/* A bare symbol is allowed when it names a flag: (point "a" unreadable). */
			if (s7_is_symbol(s7_car(p)) &&
			    flag_count)
			{
				const char*	sym = s7_symbol_name(s7_car(p));
				bool		is_flag = false;

				for (u32 i = 0; i < flag_count; i++)
				{
					if (strcmp(sym, flags[i]) == 0)
						is_flag = true;
				}
				if (is_flag)
					continue;
				join_keys(list, sizeof(list), flags, flag_count);
				return form_fail_at(ctx, s7_car(p), "%s: unknown flag '%s'. Flags: %s",
						    where, sym, list);
			}
			return form_fail_at(ctx, s7_car(p), "%s: expected an option like (name value), got %s",
					where, form_text(ctx, s7_car(p)));
		}

		join_keys(list, sizeof(list), allowed, count);
		if (!key_is_allowed(head, allowed, count))
		{
			for (u32 i = 0; i < ARRAY_COUNT(RENAMED_KEYS); i++)
			{
				if (strcmp(where, RENAMED_KEYS[i].where) != 0 || strcmp(head, RENAMED_KEYS[i].old) != 0)
					continue;
				if (RENAMED_KEYS[i].into)
					return form_fail_at(ctx, s7_car(p), "%s: %s moved into (%s ...); write (%s (%s ...))",
							    where, head, RENAMED_KEYS[i].into, RENAMED_KEYS[i].into, head);
				if (RENAMED_KEYS[i].after)
					return form_fail_moved(ctx, s7_car(p), where, head, RENAMED_KEYS[i].after);
				if (RENAMED_KEYS[i].symbol)
					return form_fail_at(ctx, s7_car(p), "%s: %s was renamed; use (%s NAME)",
							    where, head, RENAMED_KEYS[i].name);
				return form_fail_at(ctx, s7_car(p), "%s: %s was renamed; use (%s \"...\")",
						    where, head, RENAMED_KEYS[i].name);
			}
			return form_fail_at(ctx, s7_car(p), "%s: unknown option '%s'. Allowed: %s", where, head, list);
		}

		if (key_count(options, head) > 1 && !(repeatable && strcmp(head, repeatable) == 0))
		{
			s7_pointer	again = form_find(ctx, s7_cdr(p), head);	/* blame the second one */

			return form_fail_at(ctx, form_is_absent(ctx, again) ? s7_car(p) : again,
					    "%s: option '%s' is given more than once", where, head);
		}
	}

	if (!s7_is_null(ctx->sc, p))
		return form_fail(ctx, "%s: malformed list (stray dot?)", where);

	return true;
}

bool
form_check_keys_repeat(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
		       u32 count, const char* where, const char* repeatable)
{
	return check_keys_impl(ctx, options, allowed, count, where, repeatable, NULL, 0);
}

bool
form_check_keys(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
		u32 count, const char* where)
{
	return check_keys_impl(ctx, options, allowed, count, where, NULL, NULL, 0);
}

bool
form_check_keys_flags(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
		      u32 count, const char* const* flags, u32 flag_count, const char* where)
{
	return check_keys_impl(ctx, options, allowed, count, where, NULL, flags, flag_count);
}

bool
form_need(form_ctx_t* ctx, s7_pointer options, const char* key, const char* where)
{
	if (form_is_absent(ctx, form_find(ctx, options, key)))
		return form_fail(ctx, "%s: missing required option (%s ...)", where, key);

	return true;
}

/** @brief A value form must look like (key value). */
static inline bool
value_form_ok(form_ctx_t* ctx, s7_pointer form)
{
	if (s7_list_length(ctx->sc, form) == 2)
		return true;

	return form_fail_at(ctx, form, "%s: expected exactly one value, like (%s value)",
			 form_text(ctx, form), form_head_name(form));
}

bool
form_get_number(form_ctx_t* ctx, s7_pointer form, f64* out)
{
	s7_pointer	value = NULL;

	if (!value_form_ok(ctx, form))
		return false;

	value = s7_cadr(form);
	if (!s7_is_real(value))
		return form_fail_at(ctx, form, "%s: expected a number", form_text(ctx, form));

	*out = (f64)s7_real(value);
	return true;
}

bool
form_get_int(form_ctx_t* ctx, s7_pointer form, s64 min, s64 max, s64* out)
{
	s7_pointer	value = NULL;
	s64		number = 0;

	if (!value_form_ok(ctx, form))
		return false;

	value = s7_cadr(form);
	if (!s7_is_integer(value))
		return form_fail_at(ctx, form, "%s: expected a whole number", form_text(ctx, form));

	number = (s64)s7_integer(value);
	if (number < min || number > max)
		return form_fail_at(ctx, form, "%s: must be between %lld and %lld",
				 form_text(ctx, form), (long long)min, (long long)max);

	*out = number;
	return true;
}

bool
form_get_string(form_ctx_t* ctx, s7_pointer form, const char** out)
{
	s7_pointer	value = NULL;

	if (!value_form_ok(ctx, form))
		return false;

	value = s7_cadr(form);
	if (!s7_is_string(value))
		return form_fail_at(ctx, form, "%s: expected text in double quotes", form_text(ctx, form));

	*out = s7_string(value);
	return true;
}

/** @brief Words people naturally write for on/off. */
static bool
symbol_to_bool(const char* name, bool* out)
{
	static const char* const yes[] = { "on", "yes", "true" };
	static const char* const no[]  = { "off", "no", "false" };

	for (u32 i = 0; i < ARRAY_COUNT(yes); i++)
	{
		if (strcmp(name, yes[i]) == 0) { *out = true;  return true; }
		if (strcmp(name, no[i]) == 0)  { *out = false; return true; }
	}
	return false;
}

bool
form_get_bool(form_ctx_t* ctx, s7_pointer form, bool* out)
{
	s7_pointer	value = NULL;

	if (!value_form_ok(ctx, form))
		return false;

	value = s7_cadr(form);
	if (s7_is_boolean(value))
	{
		*out = s7_boolean(ctx->sc, value);
		return true;
	}

	if (s7_is_integer(value) && (s7_integer(value) == 0 || s7_integer(value) == 1))
	{
		*out = s7_integer(value) == 1;
		return true;
	}

	if (s7_is_symbol(value) && symbol_to_bool(s7_symbol_name(value), out))
		return true;

	return form_fail_at(ctx, form, "%s: expected on or off (also yes/no, true/false, 1/0)",
			 form_text(ctx, form));
}

bool
form_get_choice(form_ctx_t* ctx, s7_pointer form, const char* const* choices,
		u32 count, u32* out)
{
	char		list[256];
	s7_pointer	value = NULL;

	if (!value_form_ok(ctx, form))
		return false;

	value = s7_cadr(form);
	join_keys(list, sizeof(list), choices, count);
	if (!s7_is_symbol(value))
		return form_fail_at(ctx, form, "%s: expected one of: %s", form_text(ctx, form), list);

	for (u32 i = 0; i < count; i++)
	{
		if (!choices[i] ||
		    strcmp(s7_symbol_name(value), choices[i]) != 0)
			continue;
		*out = i;
		return true;
	}

	return form_fail_at(ctx, form, "%s: expected one of: %s", form_text(ctx, form), list);
}

bool
form_opt_number(form_ctx_t* ctx, s7_pointer options, const char* key, f64* out)
{
	s7_pointer	found = form_find(ctx, options, key);

	if (form_is_absent(ctx, found))
		return true;

	return form_get_number(ctx, found, out);
}

bool
form_opt_int(form_ctx_t* ctx, s7_pointer options, const char* key, s64 min, s64 max, s64* out)
{
	s7_pointer	found = form_find(ctx, options, key);

	if (form_is_absent(ctx, found))
		return true;

	return form_get_int(ctx, found, min, max, out);
}

bool
form_opt_string(form_ctx_t* ctx, s7_pointer options, const char* key, const char** out)
{
	s7_pointer	found = form_find(ctx, options, key);

	if (form_is_absent(ctx, found))
		return true;

	return form_get_string(ctx, found, out);
}

bool
form_opt_bool(form_ctx_t* ctx, s7_pointer options, const char* key, bool* out)
{
	s7_pointer	found = form_find(ctx, options, key);

	if (form_is_absent(ctx, found))
		return true;

	return form_get_bool(ctx, found, out);
}

bool
form_opt_choice(form_ctx_t* ctx, s7_pointer options, const char* key,
		const char* const* choices, u32 count, u32* out)
{
	s7_pointer	found = form_find(ctx, options, key);

	if (form_is_absent(ctx, found))
		return true;

	return form_get_choice(ctx, found, choices, count, out);
}

bool
form_opt_transport(form_ctx_t* ctx, s7_pointer options, const char* key, u32 traits, elk_transport_t* out)
{
	s7_pointer	found = form_find(ctx, options, key);
	char		list[256];

	if (form_is_absent(ctx, found))
		return true;
	if (!value_form_ok(ctx, found))
		return false;
	if (s7_is_symbol(s7_cadr(found)) &&
	    transport_from_name(s7_symbol_name(s7_cadr(found)), traits, out))
		return true;
	transport_list(traits, list, sizeof(list));
	return form_fail_at(ctx, found, "%s: expected one of: %s", form_text(ctx, found), list);
}

bool
form_opt_parity(form_ctx_t* ctx, s7_pointer options, const char* key, parity_t* out)
{
	static const char* const names[] = {
		[PARITY_NONE] = "none", [PARITY_EVEN] = "even", [PARITY_ODD] = "odd",
		[PARITY_MARK] = "mark", [PARITY_SPACE] = "space",
	};
	u32 index = *out;

	if (!form_opt_choice(ctx, options, key, names, ARRAY_COUNT(names), &index))
		return false;
	*out = (parity_t)index;
	return true;
}

bool
form_opt_rs485(form_ctx_t* ctx, s7_pointer options, os_rs485_t* rs485)
{
	static const char* const modes[] = {
		[RS485_OFF] = "off", [RS485_KERNEL] = "kernel", [RS485_RTS] = "rts",
	};
	static const char* const polarity[] = { "high", "low" };
	u32 mode = rs485->mode;
	u32 low  = rs485->rts_active_low;
	s64 before = rs485->delay_before_us;
	s64 after  = rs485->delay_after_us;

	if (!form_opt_choice(ctx, options, "rs485", modes, ARRAY_COUNT(modes), &mode) ||
	    !form_opt_choice(ctx, options, "rts-active", polarity, ARRAY_COUNT(polarity), &low) ||
	    !form_opt_int(ctx, options, "rts-delay-before-us", 0, 100000, &before) ||
	    !form_opt_int(ctx, options, "rts-delay-after-us", 0, 100000, &after))
		return false;
	rs485->mode            = (rs485_t)mode;
	rs485->rts_active_low  = low == 1;
	rs485->delay_before_us = (u32)before;
	rs485->delay_after_us  = (u32)after;
	return true;
}
