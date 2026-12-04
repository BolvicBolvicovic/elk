/**
 * @file
 * @brief WebAssembly-only controls of the virtual network (src/os/os_socket_wasm.c).
 */
#ifndef OS_WASM_H
#define OS_WASM_H

#include <stdbool.h>

/**
 * @brief Called by os_wait() while it waits with a nonzero timeout and nothing is ready.
 *
 * Returns false when it could not make progress (for example because it was called from inside
 * the step it would run); os_wait() then reports "nothing ready" at once instead of spinning.
 */
typedef bool	(*os_wasm_idle_fn)(void* user);

/** @brief Installs the idle callback (NULL removes it). */
void	os_wasm_set_idle(os_wasm_idle_fn fn, void* user);

/** @brief Closes every virtual socket, for a host that tears a playground down. */
void	os_wasm_reset(void);

#endif
