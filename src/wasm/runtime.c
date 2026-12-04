/**
 * @file
 * @brief Browser playground runtime: steps the contexts of the page, also while a call blocks.
 *
 * The page attaches its contexts and drives them with wasm_step() from its own loop. While a
 * blocking call (a client request, a probe) waits, os_wait() runs the idle callback below, which
 * steps the attached contexts once: the call then gets its reply from a server of the same
 * instance. A blocking call made from inside a step (a hook, a callback) cannot step again and
 * waits until its timeout, as it would on a desktop where the step holds the thread.
 */
#include "mogbus.h"
#include "os/os_wasm.h"

#define WASM_EXPORT __attribute__((used, visibility("default")))

/** @brief Limits of the runtime. */
enum
{
	WASM_MAX_CONTEXTS = 8,
};

static mogbus_t*	g_contexts[WASM_MAX_CONTEXTS];
static bool		g_stepping;

/** @brief One nonblocking step of every attached context; false when already inside one. */
static bool
step_all(void* user)
{
	(void)user;
	if (g_stepping)
		return false;
	g_stepping = true;
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
	{
		if (g_contexts[i])
			(void)mogbus_step(g_contexts[i], 0);
	}
	g_stepping = false;
	return true;
}

/** @brief Adds a context to the ones the page steps; false when all slots are taken. */
WASM_EXPORT bool
wasm_attach(mogbus_t* ctx)
{
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
	{
		if (!g_contexts[i])
		{
			g_contexts[i] = ctx;
			os_wasm_set_idle(step_all, NULL);
			return true;
		}
	}
	return false;
}

/** @brief Removes a context; call before mogbus_destroy(). */
WASM_EXPORT void
wasm_detach(mogbus_t* ctx)
{
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
	{
		if (g_contexts[i] == ctx)
			g_contexts[i] = NULL;
	}
}

/** @brief The page loop's step: one nonblocking step of every attached context. */
WASM_EXPORT void
wasm_step(void)
{
	(void)step_all(NULL);
}

/** @brief Forgets every context and closes every virtual socket (after destroying the contexts). */
WASM_EXPORT void
wasm_reset(void)
{
	for (int i = 0; i < WASM_MAX_CONTEXTS; i++)
		g_contexts[i] = NULL;
	os_wasm_reset();
}
