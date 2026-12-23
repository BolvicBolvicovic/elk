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
#include "os/os_time.h"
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

#ifdef __linux__
int
os_wait(os_wait_entry_t* entries, u32 count, int timeout_ms)
{
	return poll((struct pollfd*)entries, count, timeout_ms);
}
#else
/** @brief Most entries a call can probe for hang-up (the servers wait on at most a few dozen). */
enum
{
	WAIT_PROBE_MAX = 512,
};

/* True when sending on the socket fails for good (the peer is gone): a zero-length send reports
 * ENOTCONN/EPIPE/ECONNRESET then, and succeeds while the peer only half-closed. */
static bool
send_closed(os_socket_t fd)
{
	ssize_t	n;
#ifdef SO_NOSIGPIPE
	int	on  = 1;
	int	old = 0;
	socklen_t len = sizeof(old);

	(void)getsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &old, &len);
	(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
	n = send(fd, "", 0, MSG_DONTWAIT);
#ifdef SO_NOSIGPIPE
	(void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &old, sizeof(old));
#endif
	return n < 0 &&
	       errno != EAGAIN &&
	       errno != EWOULDBLOCK &&
	       errno != EINTR;
}

int
os_wait(os_wait_entry_t* entries, u32 count, int timeout_ms)
{
	bool	probe[WAIT_PROBE_MAX];
	u32	probes = 0;
	u64	start  = timeout_ms > 0 ? os_real_now_us() / 1000 : 0;
	int	rc;

	/* macOS poll() reports nothing for an entry without events, not even a hang-up or reset, which
	 * the servers rely on (Linux always reports them) to free a connection whose delayed reply is
	 * pending. Watch such sockets for POLLIN and keep only the hang-up bits of the answer. */
	for (u32 i = 0; i < count && i < WAIT_PROBE_MAX; i++)
	{
		probe[i] = entries[i].events == 0 &&
			   entries[i].fd != OS_SOCKET_INVALID;
		if (probe[i])
		{
			entries[i].events = POLLIN;
			probes++;
		}
	}
	rc = poll((struct pollfd*)entries, count, timeout_ms);
	if (probes > 0)
	{
		rc = rc < 0 ? rc : 0;
		for (u32 i = 0; i < count && i < WAIT_PROBE_MAX; i++)
		{
			if (probe[i])
			{
				entries[i].events = 0;
				if (rc >= 0)
					entries[i].revents &= (OS_WAIT_HUP | OS_WAIT_ERR | OS_WAIT_INVAL);
			}
			if (rc >= 0 && entries[i].revents != 0)
				rc++;
		}
		/* Only unread data woke it: wait again for the rest of the time without the probes. */
		if (rc == 0 &&
		    timeout_ms != 0 &&
		    (timeout_ms < 0 ||
		     os_real_now_us() / 1000 - start < (u64)timeout_ms))
		{
			int left = timeout_ms < 0 ? -1 : timeout_ms - (int)(os_real_now_us() / 1000 - start);

			rc = poll((struct pollfd*)entries, count, left);
		}
	}

	/* macOS reports any FIN from the peer, a half-close (shutdown(SHUT_WR)) included, as POLLHUP;
	 * Linux reports POLLIN (read returns 0) and keeps POLLHUP for a connection that cannot send
	 * either (a closed AF_UNIX peer, a hung-up PTY). Servers rely on that to finish a pending
	 * response after a client's half-close. A socket peek tells a FIN or queued data from a reset,
	 * and a zero-length send whether the connection can still send: only then the hang-up is real.
	 * Other descriptors (PTYs, serial) keep their POLLHUP. */
	for (u32 i = 0; rc > 0 && i < count; i++)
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
	return rc;
}
#endif
