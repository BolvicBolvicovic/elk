/**
 * @file
 * @brief The vlib swissmap implementation (SWISSMAP_IMPL) for the library and the binary.
 */
/**
 * @brief The project's only vlib swissmap implementation, so libelk is self-contained.
 *
 * The test runner (vlib/vtest.c) defines its own, so the Makefile leaves this file out of the
 * test binary, as it does arena_impl.c.
 */
#include "vlib/macros.h"
#define SWISSMAP_IMPL
#include "vlib/swissmap.h"
