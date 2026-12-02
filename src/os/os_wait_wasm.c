/**
 * @file
 * @brief WebAssembly os_wait(): a nonblocking readiness scan of the virtual network.
 *
 * A browser cannot block the calling thread inside wasm, so the timeout is ignored and the call
 * reports what is ready now. The host drives progress by calling mogbus_step(ctx, 0) from its
 * own event loop; a server step with a zero wait never needs os_wait() to sleep.
 */
#include "os/os_net_wasm.h"
#include "os/os_wait.h"

int
os_wait(os_wait_entry_t* entries, u32 count, int timeout_ms)
{
	int ready = 0;

	(void)timeout_ms;
	for (u32 i = 0; i < count; i++)
	{
		os_wait_entry_t* e = &entries[i];

		e->revents = 0;
		if (!os_socket_valid(e->fd))
			continue;
		e->revents = wasm_net_revents(e->fd, e->events) &
			     (short)(e->events | OS_WAIT_ERR | OS_WAIT_HUP | OS_WAIT_INVAL);
		if (e->revents)
			ready++;
	}
	return ready;
}
