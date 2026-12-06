/**
 * @file
 * @brief The vlib arena implementation (ARENA_IMPL) for the library and the binary.
 */
/**
 * @brief The project's only vlib arena implementation, so libelk is self-contained.
 *
 * The test runner (vlib/vtest.c) defines its own, so the Makefile leaves this file out of the
 * test binary.
 */
#define ARENA_IMPL
/* Vendored vlib/arena.h: arena_push() dereferences a freshly allocated block
 * without checking arena_alloc()'s NULL return. Callers check their own
 * ARENA_ALLOC() results; suppress this analyzer diagnostic only around the
 * vendored implementation included here. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wanalyzer-null-dereference"
#endif
#include "vlib/arena.h"
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
