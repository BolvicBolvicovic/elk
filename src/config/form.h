#ifndef FORM_H
#define FORM_H

/**
 * @file
 * @brief Helpers to read the config forms that s7 hands back.
 *
 * A config is plain data: lists like (port 1502) or (point "p" (id (modbus (holding 0)))).
 * "options" below means the list of such (key value...) forms inside a parent form.
 * Every function reports problems in ctx->err in plain words and returns false.
 * The opt_* functions leave `out` untouched when the option is absent.
 */

#include "device/remote.h"
#include "os/os_serial.h"
#include "util/transport.h"
#include "vlib/arena.h"
#include "vlib/c_types.h"
#include "third_party/s7/s7.h"
#include <stdbool.h>

typedef struct form_ctx_t form_ctx_t;
typedef struct form_scope_t form_scope_t;

/** @brief Context shared by the config parsers: s7 scheme, error buffer and scratch arena. */
struct form_ctx_t
{
	s7_scheme*	sc;
	char		err[1024];	/**< message of the first failure; config_load copies it to config_t.error */
	const char*	source;		/**< file the text came from, NULL for text in memory (prefix of err) */
	s7_pointer	at;		/**< innermost form being read; its line prefixes err (NULL: no line) */
	arena_t*	scratch;	/**< temporary storage for copied form text */
	void*		machine_state;	/**< opaque config_machine parser state */
	char		remote_names[REMOTE_MAX][REMOTE_NAME_MAX];	/**< remotes statements may name, by index */
	u32		remote_count;
	u8		remote_mqtt;	/**< bit i set: remote i is an MQTT publisher, which takes no Modbus requests */
};

/**
 * @brief Writes a printf-style message in ctx->err, prefixed with the position of ctx->at.
 *
 * The prefix is `FILE:LINE: ` for a config read from a file, `line LINE: ` for text in memory,
 * and the file alone (`FILE: `) or nothing when no line is known. Always returns false.
 */
bool		form_fail(form_ctx_t* ctx, const char* fmt, ...) __attribute__((format(printf, 2, 3)));

/** @brief form_fail() about the given line of the text (0: none), for what is not one form. */
bool		form_fail_line(form_ctx_t* ctx, s32 line, const char* fmt, ...)
		__attribute__((format(printf, 3, 4)));

/** @brief form_fail() about `form`: the message gets the line of that form (when it has one). */
bool		form_fail_at(form_ctx_t* ctx, s7_pointer form, const char* fmt, ...)
		__attribute__((format(printf, 3, 4)));

/**
 * @brief Makes `form` the form later failures are about, if the reader recorded its line.
 *
 * Call it when entering a top-level form; inside a parser use FORM_SCOPE().
 */
void		form_enter(form_ctx_t* ctx, s7_pointer form);

/** @brief The form that was current before a FORM_SCOPE(); restored when the scope ends. */
struct form_scope_t
{
	form_ctx_t*	ctx;
	s7_pointer	saved;
};

static inline void
form_scope_end(form_scope_t* scope)
{
	scope->ctx->at = scope->saved;
}

static inline form_scope_t
form_scope_begin(form_ctx_t* ctx, s7_pointer form)
{
	form_scope_t	scope = { .ctx = ctx, .saved = ctx->at };

	form_enter(ctx, form);
	return scope;
}

/**
 * @brief First statement of a parser of `form`: failures in the function (and in what it calls)
 *        name the line of `form`, and the previous form is current again when it returns.
 */
#define FORM_SCOPE(ctx, form) \
	form_scope_t	form_scope_ __attribute__((cleanup(form_scope_end))) = form_scope_begin(ctx, form)

/**
 * @brief Reads all forms of `text` with the s7 reader, without evaluating any of them.
 *
 * `ctx->sc` must be an s7 scheme. On failure returns false with the message in ctx->err, led by
 * `line LINE: ` (or the source of ctx).
 */
bool	config_read_forms(form_ctx_t* ctx, const char* text, s7_pointer* forms);

/**
 * @brief Prints a form the way it was written, for error messages.
 *
 * Valid until the next s7 allocation.
 */
const char*	form_text(form_ctx_t* ctx, s7_pointer form);

/**
 * @brief The forms of `list` printed one after the other, separated by a space, in ctx->scratch.
 *
 * `head` keeps only the forms that start with that symbol (NULL = all of them). NULL, with a
 * message in ctx->err, when the scratch arena is full.
 */
const char*	form_list_text(form_ctx_t* ctx, s7_pointer list, const char* head);

/**
 * @brief `form` printed in full, in ctx->scratch (form_text() cuts a long list short with `...`).
 *
 * NULL, with a message in ctx->err, when the scratch arena is full.
 */
const char*	form_full_text(form_ctx_t* ctx, s7_pointer form);

/**
 * @brief Name of the first symbol of a form like (key value).
 *
 * NULL if form is not such a list.
 */
const char*	form_head_name(s7_pointer form);

/**
 * @brief form_fail_at() for a key that moved into the string right after the parent keyword.
 *
 * `where` names the parent form, `key` the removed key and `after` the keyword the string
 * now follows.
 */
bool		form_fail_moved(form_ctx_t* ctx, s7_pointer form, const char* where,
				const char* key, const char* after);

/**
 * @brief Finds the first (key ...) in options.
 *
 * Returns s7_nil when absent.
 */
s7_pointer	form_find(form_ctx_t* ctx, s7_pointer options, const char* key);

bool		form_is_absent(form_ctx_t* ctx, s7_pointer found);

/**
 * @brief Checks that options is a proper list of (key ...) forms, every key is in `allowed`,
 *        and no key appears twice.
 *
 * `where` names the parent form in messages.
 */
bool		form_check_keys(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
				u32 count, const char* where);

/** @brief form_check_keys() where the key `repeatable` (or NULL) may appear any number of times. */
bool		form_check_keys_repeat(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
				       u32 count, const char* where, const char* repeatable);

/**
 * @brief form_check_keys() where the keys in `flags` may also appear as bare symbols
 *        (`(point "a" readable)`); any other bare symbol is an error.
 */
bool		form_check_keys_flags(form_ctx_t* ctx, s7_pointer options, const char* const* allowed,
				      u32 count, const char* const* flags, u32 flag_count,
				      const char* where);

/** @brief Fails if `key` is missing from options. */
bool		form_need(form_ctx_t* ctx, s7_pointer options, const char* key, const char* where);

/**
 * @name Readers for one (key value) form
 * Each returns false with a message in ctx->err when the value is missing or invalid. A choice
 * list is a name table indexed by an enum: `*out` is the index of the name, and NULL entries
 * (values the config cannot spell) are skipped.
 * @{
 */
bool		form_get_number(form_ctx_t* ctx, s7_pointer form, f64* out);
bool		form_get_int(form_ctx_t* ctx, s7_pointer form, s64 min, s64 max, s64* out);
bool		form_get_string(form_ctx_t* ctx, s7_pointer form, const char** out);
bool		form_get_bool(form_ctx_t* ctx, s7_pointer form, bool* out);
bool		form_get_choice(form_ctx_t* ctx, s7_pointer form, const char* const* choices,
				u32 count, u32* out);
/** @} */

/**
 * @name Readers for an optional key in options
 * Each leaves `out` untouched when the key is absent and returns false only for an invalid value.
 * @{
 */
bool		form_opt_number(form_ctx_t* ctx, s7_pointer options, const char* key, f64* out);
bool		form_opt_int(form_ctx_t* ctx, s7_pointer options, const char* key,
			     s64 min, s64 max, s64* out);
bool		form_opt_string(form_ctx_t* ctx, s7_pointer options, const char* key, const char** out);
bool		form_opt_bool(form_ctx_t* ctx, s7_pointer options, const char* key, bool* out);
bool		form_opt_choice(form_ctx_t* ctx, s7_pointer options, const char* key,
				const char* const* choices, u32 count, u32* out);
/** @brief A (key NAME) naming one of the modes with any of `traits` (see util/transport.h). */
bool		form_opt_transport(form_ctx_t* ctx, s7_pointer options, const char* key, u32 traits,
			      elk_transport_t* out);
/** @brief A (key none|even|odd|mark|space): the one table of parity names. */
bool		form_opt_parity(form_ctx_t* ctx, s7_pointer options, const char* key, parity_t* out);

/**
 * @brief The four RS-485 keys: (rs485 off|kernel|rts), (rts-active high|low), (rts-delay-before-us N)
 * and (rts-delay-after-us N), 0 to 100000; the one table of RS-485 mode names.
 *
 * Keys that are absent leave the matching field of `rs485` as it is.
 */
bool		form_opt_rs485(form_ctx_t* ctx, s7_pointer options, os_rs485_t* rs485);
/** @} */

#endif
