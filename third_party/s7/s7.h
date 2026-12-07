/*
 * s7.h -- the vendored s7 Scheme reader, trimmed for elk.
 *
 * This is a trimmed copy of s7 (upstream version 10.6, 14-Apr-2023, https://ccrma.stanford.edu/software/snd/snd/s7.html).
 * The execution-related parts of s7 have been removed: the evaluator and its optimizer, closures,
 * macros, continuations, catch/throw, the built-in procedure library, the eval, call, apply, load
 * and define APIs, the REPL and the Scheme code s7_init used to evaluate.  What remains is what elk
 * needs to read configuration files as data: the reader (s7_read), the data types (pairs, symbols,
 * strings, characters, numbers, vectors, string ports), the garbage collector, the printer
 * (s7_object_to_string) and the accessors declared below.  Nothing here can run Scheme code.
 *
 * The licence is in LICENSE (BSD zero clause).
 */

#ifndef S7_H
#define S7_H

#define S7_VERSION "10.6"
#define S7_DATE "14-Apr-2023"
#define S7_MAJOR_VERSION 10
#define S7_MINOR_VERSION 6

#include <stdint.h>           /* for int64_t */

typedef int64_t s7_int;
typedef double s7_double;

#ifndef __cplusplus
#ifndef _MSC_VER
  #include <stdbool.h>
#else
#ifndef true
  #define bool	unsigned char
  #define true	1
  #define false	0
#endif
#endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s7_scheme s7_scheme;
typedef struct s7_cell *s7_pointer;

bool s7_boolean(s7_scheme *sc, s7_pointer x);
s7_pointer s7_cadddr(s7_pointer p);
s7_pointer s7_caddr(s7_pointer p);
s7_pointer s7_cadr(s7_pointer p);
s7_pointer s7_car(s7_pointer p);
s7_pointer s7_cddr(s7_pointer p);
s7_pointer s7_cdr(s7_pointer p);
void s7_close_input_port(s7_scheme *sc, s7_pointer p);
void s7_close_output_port(s7_scheme *sc, s7_pointer p);
s7_pointer s7_cons(s7_scheme *sc, s7_pointer a, s7_pointer b);
s7_pointer s7_eof_object(s7_scheme *sc);
void s7_free(s7_scheme *sc);
s7_int s7_gc_protect(s7_scheme *sc, s7_pointer x);
s7_pointer s7_gc_protect_via_stack(s7_scheme *sc, s7_pointer x);
void s7_gc_unprotect_at(s7_scheme *sc, s7_int loc);
const char *s7_get_output_string(s7_scheme *sc, s7_pointer out_port);
s7_scheme *s7_init(void);
s7_int s7_integer(s7_pointer p);
bool s7_is_boolean(s7_pointer x);
bool s7_is_integer(s7_pointer p);
bool s7_is_null(s7_scheme *sc, s7_pointer p);
bool s7_is_pair(s7_pointer p);
bool s7_is_proper_list(s7_scheme *sc, s7_pointer p);
bool s7_is_real(s7_pointer p);
bool s7_is_string(s7_pointer p);
bool s7_is_symbol(s7_pointer p);
bool s7_is_valid(s7_scheme *sc, s7_pointer arg);
s7_int s7_list_length(s7_scheme *sc, s7_pointer a);
s7_pointer s7_list_ref(s7_scheme *sc, s7_pointer lst, s7_int num);
s7_pointer s7_make_complex(s7_scheme *sc, s7_double a, s7_double b);
s7_pointer s7_make_integer(s7_scheme *sc, s7_int num);
s7_pointer s7_make_real(s7_scheme *sc, s7_double num);
s7_pointer s7_make_semipermanent_string(s7_scheme *sc, const char *str);
s7_pointer s7_make_string(s7_scheme *sc, const char *str);
s7_pointer s7_make_string_with_length(s7_scheme *sc, const char *str, s7_int len);
s7_pointer s7_make_string_wrapper(s7_scheme *sc, const char *str);
s7_pointer s7_nil(s7_scheme *sc);
s7_double s7_number_to_real_with_caller(s7_scheme *sc, s7_pointer x, const char *caller);
s7_pointer s7_object_to_string(s7_scheme *sc, s7_pointer arg, bool use_write);
int32_t s7_pair_line(s7_pointer p);
s7_pointer s7_open_input_string(s7_scheme *sc, const char *input_string);
s7_pointer s7_open_output_string(s7_scheme *sc);
s7_pointer s7_peek_char(s7_scheme *sc, s7_pointer port);
const char *s7_port_filename(s7_scheme *sc, s7_pointer x);
s7_int s7_port_position(s7_pointer x);
s7_pointer s7_read(s7_scheme *sc, s7_pointer port);
s7_double s7_real(s7_pointer p);
s7_pointer s7_reverse(s7_scheme *sc, s7_pointer a);
s7_pointer s7_set_car(s7_pointer p, s7_pointer q);
s7_pointer s7_set_current_error_port(s7_scheme *sc, s7_pointer port);
const char *s7_string(s7_pointer p);
s7_pointer s7_symbol_local_value(s7_scheme *sc, s7_pointer sym, s7_pointer local_env);
const char *s7_symbol_name(s7_pointer p);
s7_pointer s7_symbol_value(s7_scheme *sc, s7_pointer sym);

#ifdef __cplusplus
}
#endif

#endif
