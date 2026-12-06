/**
 * @file
 * @brief POSIX os_wait() on top of poll().
 */
#include "os/os_wait.h"
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <sys/socket.h>

_Static_assert(sizeof(os_wait_entry_t) == sizeof(struct pollfd) &&
	       offsetof(os_wait_entry_t, events) == offsetof(struct pollfd, events) &&
	       offsetof(os_wait_entry_t, revents) == offsetof(struct pollfd, revents),
	       "os_wait_entry_t must match struct pollfd");
_Static_assert(OS_WAIT_IN == POLLIN &&
	       OS_WAIT_OUT == POLLOUT &&
	       OS_WAIT_ERR == POLLERR &&
	       OS_WAIT_HUP == POLLHUP &&
	       OS_WAIT_INVAL == POLLNVAL,
	       "OS_WAIT_* must be the poll() bits");

bool
os_wait_watchable(os_socket_t fd)
{
	(void)fd;
	return true;
}

int
os_wait(os_wait_entry_t* entries, u32 count, int timeout_ms)
{
	int	rc = poll((struct pollfd*)entries, count, timeout_ms);

#ifndef __linux__
	/* macOS and the BSDs report a peer's FIN (half-close) as POLLHUP; Linux reports POLLIN (read
	 * returns 0) and keeps POLLHUP for a fully closed connection. Servers rely on that to finish
	 * a pending response after a client's shutdown(SHUT_WR). A socket peek tells a FIN or queued
	 * data (readable) from a reset (error); other descriptors (PTYs, serial) keep their POLLHUP. */
	for (int i = 0; rc > 0 && i < (int)count; i++)
	{
		os_wait_entry_t*	e = &entries[i];
		char			byte;
		ssize_t			n;

		if (!(e->revents & POLLHUP) ||
		    (e->revents & POLLERR))
			continue;
		n = recv(e->fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
		if (n >= 0)
			e->revents = (e->revents & ~POLLHUP) | (e->events & OS_WAIT_IN);
		else if (errno == ECONNRESET)
			e->revents |= POLLERR;
	}
#endif
	return rc;
}
