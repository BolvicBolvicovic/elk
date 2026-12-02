/**
 * @file
 * @brief WebAssembly os_mutex_t: a recursive depth counter for the single-threaded runtime.
 *
 * The wasm build is single-threaded and has no pthreads, so the context lock only has to count
 * recursive entries. The library's lock therefore keeps its always-on semantics without pulling
 * a thread runtime into the page; the opaque storage is large enough should this ever change.
 */
#include "os/os_mutex.h"
#include "vlib/c_types.h"
#include <string.h>

typedef struct wasm_mutex_t wasm_mutex_t;

/** @brief The counter stored in os_mutex_t.opaque. */
struct wasm_mutex_t
{
	u32	depth;
};

_Static_assert(sizeof(wasm_mutex_t) <= sizeof(os_mutex_t), "os_mutex_t too small");
_Static_assert(_Alignof(wasm_mutex_t) <= _Alignof(os_mutex_t), "os_mutex_t misaligned");

static wasm_mutex_t*
impl(os_mutex_t* mutex)
{
	return (wasm_mutex_t*)mutex->opaque;
}

bool
os_mutex_init(os_mutex_t* mutex)
{
	memset(mutex, 0, sizeof(*mutex));
	return true;
}

void
os_mutex_destroy(os_mutex_t* mutex)
{
	memset(mutex, 0, sizeof(*mutex));
}

void
os_mutex_lock(os_mutex_t* mutex)
{
	impl(mutex)->depth++;
}

void
os_mutex_unlock(os_mutex_t* mutex)
{
	wasm_mutex_t* m = impl(mutex);

	if (m->depth > 0)
		m->depth--;
}
