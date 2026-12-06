/**
 * @file
 * @brief POSIX os_wait() on top of poll().
 */
#include "os/os_wait.h"
#include <errno.h>
#include <poll.h>
#include <stddef.h>
#include <sys/socket.h>
#ifndef __linux__
#include <sys/event.h>
#include <sys/time.h>
#include <unistd.h>
#endif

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

#ifndef __linux__
/* True when the socket can send no more (the peer is gone): kqueue flags EV_EOF on its write filter. */
static bool
send_closed(os_socket_t fd)
{
	struct kevent		change;
	struct kevent		event;
	struct timespec		none = { 0, 0 };
	int			kq = kqueue();
	int			n;
	bool			closed = false;

	if (kq < 0)
		return true;
	EV_SET(&change, (uintptr_t)fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, 0, 0, NULL);
	n = kevent(kq, &change, 1, &event, 1, &none);
	closed = n > 0 &&
		 (event.flags & EV_EOF);
	close(kq);
	return closed;
}
#endif

int
os_wait(os_wait_entry_t* entries, u32 count, int timeout_ms)
{
	int	rc = poll((struct pollfd*)entries, count, timeout_ms);

#ifndef __linux__
	/* macOS reports any FIN from the peer, a half-close (shutdown(SHUT_WR)) included, as POLLHUP;
	 * Linux reports POLLIN (read returns 0) and keeps POLLHUP for a connection that cannot send
	 * either (a closed AF_UNIX peer, a hung-up PTY). Servers rely on that to finish a pending
	 * response after a client's half-close. A socket peek tells a FIN or queued data from a reset,
	 * and a write-readiness probe whether the connection can still send: only then the hang-up
	 * is real. Other descriptors (PTYs, serial) keep their POLLHUP. */
	for (int i = 0; rc > 0 && i < (int)count; i++)
	{
		os_wait_entry_t*	e = &entries[i];
		char			byte;
		ssize_t			n;

		if (!(e->revents & POLLHUP) ||
		    (e->revents & POLLERR))
			continue;
		n = recv(e->fd, &byte, 1, MSG_PEEK | MSG_DONTWAIT);
		if (n < 0)
		{
			if (errno == ECONNRESET)
				e->revents |= POLLERR;
			continue;
		}
		if (!send_closed(e->fd))
			e->revents = (e->revents & ~POLLHUP) | (e->events & OS_WAIT_IN);
	}
#endif
#endif
	return rc;
}
