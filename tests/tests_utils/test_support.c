#define _GNU_SOURCE
#include "tests/tests_utils/test_support.h"
#include "tests/tests_utils/test_os.h"
#include "elk.h"
#include "vtest.h"
#include "vlib/arena.h"
#include "modbus/ascii.h"
#include "modbus/rtu.h"
#include "os/os_time.h"
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <signal.h>
#if defined(__linux__)
#include <sys/prctl.h>
#endif
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(__APPLE__)
/* No MSG_NOSIGNAL (macOS): a send to a closed peer must not kill the test process. */
__attribute__((constructor)) static void
ts_ignore_sigpipe(void)
{
	signal(SIGPIPE, SIG_IGN);
}
#endif

/* Process and temporary-file helpers. */

bool
ts_verbose(void)
{
	const char* v = getenv("ELK_TEST_VERBOSE");

	return v && v[0] && strcmp(v, "0") != 0;
}

#ifndef _WIN32  /* Windows: test_support_win32.c */
bool
ts_temp_file(char* path, size_t cap, const char* tmpl)
{
	int fd;

	snprintf(path, cap, "%s", tmpl);
	fd = mkstemp(path);
	if (fd < 0)
	{
		path[0] = '\0';
		return false;
	}
	close(fd);
	return true;
}

bool
ts_write_config(ts_server_t* s, const char* tmpl, const char* text)
{
	FILE* file;
	int   fd;

	snprintf(s->config, sizeof(s->config), "%s", tmpl);
	fd = mkstemp(s->config);
	if (fd < 0)
	{
		s->config[0] = '\0';
		return false;
	}
	file = fdopen(fd, "w");
	if (!file)
	{
		close(fd);
		unlink(s->config);
		s->config[0] = '\0';
		return false;
	}
	fputs(text, file);
	fclose(file);
	return true;
}
#endif

bool
ts_file_contains(const char* path, const char* needle)
{
	FILE* file;
	char  line[512];
	bool  found = false;

	if (!path[0])
		return false;
	file = fopen(path, "r");
	if (!file)
		return false;
	while (fgets(line, sizeof(line), file))
	{
		if (strstr(line, needle))
		{
			found = true;
			break;
		}
	}
	fclose(file);
	return found;
}

void
ts_dump_stderr(const ts_server_t* s)
{
	FILE* file;
	char  line[512];

	if (!s->stderr_path[0])
		return;
	file = fopen(s->stderr_path, "r");
	if (!file)
		return;
	fprintf(stderr, "--- %s stderr (%s) ---\n", s->label, s->stderr_path);
	while (fgets(line, sizeof(line), file))
		fputs(line, stderr);
	fprintf(stderr, "--- end %s stderr ---\n", s->label);
	fclose(file);
}

void
ts_server_init(ts_server_t* s, const char* label)
{
	memset(s, 0, sizeof(*s));
	s->pid       = -1;
	s->master_fd = -1;
	s->probe_family = AF_INET;
	s->flags     = TS_CAPTURE_STDERR | TS_CLEAN_EXIT;
	snprintf(s->label, sizeof(s->label), "%s", label);
	snprintf(s->ready_needle, sizeof(s->ready_needle), "listening on");
}

#ifndef _WIN32  /* Windows: test_support_win32.c */
/* waitid with WNOWAIT notices an early exit without reaping it. */
bool
ts_process_done(pid_t pid)
{
	siginfo_t info = { 0 };

	return waitid(P_PID, (id_t)pid, &info, WEXITED | WNOHANG | WNOWAIT) == 0 &&
	       info.si_pid == pid;
}

bool
ts_wait_pid(pid_t pid, int* status, u32 timeout_ms)
{
	u64 deadline = (os_real_now_us() / 1000) + timeout_ms;

	for (;;)
	{
		pid_t done = waitpid(pid, status, WNOHANG);

		if (done == pid)
			return true;
		if (done < 0 && errno == ECHILD)
			return false;
		if ((os_real_now_us() / 1000) >= deadline)
		{
			kill(pid, SIGKILL);
			return waitpid(pid, status, 0) == pid;
		}
		usleep(TS_STOP_POLL_US);
	}
}

/* Verbose runs keep stderr on the console, so use a connection probe instead.
 * Network fixtures set probe_port; CLI fixtures keep the historical short wait. */
static bool
server_wait_ready_verbose(ts_server_t* s, pid_t pid)
{
	if (!s->probe_port)
	{
		usleep(TS_START_FALLBACK_MS * 1000);
		return kill(pid, 0) == 0;
	}
	for (u32 i = 0; i < 300; i++)
	{
		int fd = ts_connect_loopback(s->probe_port, s->probe_family, 50);

		if (fd >= 0)
		{
			close(fd);
			usleep(50000); /* let the server reap the probe connection */
			return true;
		}
		usleep(10000);
	}
	return false;
}

bool
ts_wait_startup(ts_server_t* s, pid_t pid)
{
	u64 deadline;

	if (!s->stderr_path[0])
		return server_wait_ready_verbose(s, pid);

	deadline = (os_real_now_us() / 1000) + TS_START_TIMEOUT_MS;
	for (;;)
	{
		if (ts_file_contains(s->stderr_path, s->ready_needle))
			return kill(pid, 0) == 0;
		if (ts_process_done(pid))
		{
			if (s->flags & TS_EXIT_IS_READY)
				return kill(pid, 0) == 0;
			fprintf(stderr, "%s: pid %d exited before readiness\n", s->label, (int)pid);
			ts_dump_stderr(s);
			return false;
		}
		if ((os_real_now_us() / 1000) >= deadline)
		{
			fprintf(stderr, "%s: pid %d never became ready\n", s->label, (int)pid);
			ts_dump_stderr(s);
			return false;
		}
		usleep(TS_READY_POLL_MS * 1000);
	}
}

bool
ts_server_start(ts_server_t* s, char* const argv[])
{
	bool capture_err = (s->flags & TS_CAPTURE_STDERR) && !ts_verbose();
	bool capture_out = (s->flags & TS_CAPTURE_STDOUT) && !ts_verbose();

	/* Callers that need the log path before starting (CLI checks) create it themselves. */
	if (capture_err && !s->stderr_path[0] &&
	    !ts_temp_file(s->stderr_path, sizeof(s->stderr_path), "/tmp/elk-stderr-XXXXXX"))
		return false;
	if (capture_out && !s->stdout_path[0] &&
	    !ts_temp_file(s->stdout_path, sizeof(s->stdout_path), "/tmp/elk-stdout-XXXXXX"))
		goto fail;

	s->pid = fork();
	if (s->pid == 0)
	{
		if ((s->flags & TS_NULL_STDIN) && !freopen("/dev/null", "r", stdin))
			_exit(127);
		if (capture_out)
		{
			if (!freopen(s->stdout_path, "w", stdout))
				_exit(127);
			setvbuf(stdout, NULL, _IONBF, 0);
		}
		else if ((s->flags & TS_NULL_STDOUT) && !freopen("/dev/null", "w", stdout))
			_exit(127);
		if (capture_err && !freopen(s->stderr_path, "w", stderr))
			_exit(127);
		if (capture_err)
			setvbuf(stderr, NULL, _IONBF, 0);
		if (s->nofile > 0)
		{
			struct rlimit lim = { .rlim_cur = s->nofile, .rlim_max = s->nofile };

			if (setrlimit(RLIMIT_NOFILE, &lim) < 0)
				_exit(126);
		}
		if (s->flags & TS_DEATH_SIGNAL)
		{
#if defined(__linux__)
			prctl(PR_SET_PDEATHSIG, SIGTERM);
#endif
			if (getppid() == 1)
				_exit(0);
		}
		execv(argv[0], argv);
		_exit(127);
	}
	if (s->pid <= 0)
		goto fail;

	if (ts_wait_startup(s, s->pid))
		return true;

	/* Startup failed: clean up the child and temp files before returning. */
	(void)ts_server_stop(s);
	return false;

fail:
	if (s->config[0])
		unlink(s->config);
	if (s->stderr_path[0])
		unlink(s->stderr_path);
	if (s->stdout_path[0])
		unlink(s->stdout_path);
	s->config[0] = '\0';
	s->stderr_path[0] = '\0';
	s->stdout_path[0] = '\0';
	s->nofile = 0;
	return false;
}

bool
ts_server_stop(ts_server_t* s)
{
	int  status = 0;
	bool reaped = false;
	bool ok     = true;
	pid_t pid   = s->pid;

	s->pid = -1;
	if (s->master_fd >= 0)
	{
		close(s->master_fd);
		s->master_fd = -1;
	}
	if (pid > 0)
	{
		kill(pid, SIGTERM);
		for (u32 i = 0; i < TS_STOP_ATTEMPTS; i++)
		{
			pid_t done = waitpid(pid, &status, WNOHANG);

			if (done == pid)
			{
				reaped = true;
				break;
			}
			if (done < 0 && errno == ECHILD)
			{
				ok = false;
				break;
			}
			usleep(TS_STOP_POLL_US);
		}
		if (!reaped && ok && waitpid(pid, &status, WNOHANG) != pid)
		{
			kill(pid, SIGKILL);
			reaped = waitpid(pid, &status, 0) == pid;
		}
		if (reaped)
		{
			if (s->flags & TS_CLEAN_EXIT)
				ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
			else
				ok = WIFEXITED(status) ? WEXITSTATUS(status) == 0 : WIFSIGNALED(status);
		}
	}
	if (!ok)
	{
		ts_dump_stderr(s);
		fprintf(stderr, "%s: pid %d exited=%d status=%d signal=%d\n", s->label, (int)pid,
			WIFEXITED(status), WIFEXITED(status) ? WEXITSTATUS(status) : -1,
			WIFSIGNALED(status) ? WTERMSIG(status) : -1);
	}

	if (s->config[0])
		unlink(s->config);
	if (s->stderr_path[0])
		unlink(s->stderr_path);
	if (s->stdout_path[0])
		unlink(s->stdout_path);
	s->config[0] = '\0';
	s->stderr_path[0] = '\0';
	s->stdout_path[0] = '\0';
	s->nofile = 0;
	return ok;
}

void
ts_server_cleanup(ts_server_t* s)
{
	pid_t pid = s->pid;

	s->pid = -1;
	if (s->master_fd >= 0)
	{
		close(s->master_fd);
		s->master_fd = -1;
	}
	if (pid > 0)
	{
		kill(pid, SIGTERM);
		(void)ts_wait_pid(pid, NULL, TS_STOP_ATTEMPTS * TS_STOP_POLL_US / 1000);
	}

	if (s->config[0])
		unlink(s->config);
	if (s->stderr_path[0])
		unlink(s->stderr_path);
	if (s->stdout_path[0])
		unlink(s->stdout_path);
	s->config[0] = '\0';
	s->stderr_path[0] = '\0';
	s->stdout_path[0] = '\0';
	s->nofile = 0;
}
#endif

#ifndef _WIN32
int
ts_exec(char* const argv[], const char* input, char* out, size_t cap)
{
	int   in_pipe[2];
	int   out_pipe[2];
	pid_t pid;
	size_t used = 0;
	int   status = 0;

	out[0] = '\0';
	if (pipe(in_pipe) < 0)
		return -1;
	if (pipe(out_pipe) < 0)
	{
		close(in_pipe[0]);
		close(in_pipe[1]);
		return -1;
	}
	pid = fork();
	if (pid == 0)
	{
		dup2(in_pipe[0], STDIN_FILENO);
		dup2(out_pipe[1], STDOUT_FILENO);
		dup2(out_pipe[1], STDERR_FILENO);
		close(in_pipe[0]);
		close(in_pipe[1]);
		close(out_pipe[0]);
		close(out_pipe[1]);
		execv(argv[0], argv);
		_exit(127);
	}
	close(in_pipe[0]);
	close(out_pipe[1]);
	if (pid < 0)
	{
		close(in_pipe[1]);
		close(out_pipe[0]);
		return -1;
	}
	if (input && input[0] && write(in_pipe[1], input, strlen(input)) < 0)
		status = -1;
	close(in_pipe[1]);
	for (;;)
	{
		char    sink[512];
		ssize_t n = read(out_pipe[0], used + 1 < cap ? out + used : sink, used + 1 < cap ? cap - 1 - used : sizeof(sink));

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		if (used + 1 < cap)
			used += (size_t)n;
	}
	close(out_pipe[0]);
	out[used] = '\0';
	if (waitpid(pid, &status, 0) != pid)
		return -1;
	return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}
#endif

int
ts_split_args(char* line, char* argv[], int max)
{
	int n = 0;

	while (*line && n < max - 1)
	{
		char* w;

		while (*line == ' ')
			line++;
		if (!*line)
			break;
		argv[n++] = w = line;
		for (bool quoted = false; *line && (quoted || *line != ' '); line++)
		{
			if (*line == '\'')
				quoted = !quoted;
			else
				*w++ = *line;
		}
		if (*line)
			line++;
		*w = '\0';
	}
	argv[n] = NULL;
	return n;
}

/* fd and socket I/O. */

bool
ts_send_fd(int fd, const u8* buf, u32 len)
{
	while (len > 0)
	{
		ssize_t sent = write(fd, buf, len);

		if (sent < 0 && errno == EINTR)
			continue;
		if (sent <= 0)
			return false;
		buf += sent;
		len -= (u32)sent;
	}
	return true;
}

bool
ts_send_socket(int fd, const u8* buf, u32 len)
{
	while (len > 0)
	{
		ssize_t sent = send(fd, buf, len, MSG_NOSIGNAL);

		if (sent < 0 && errno == EINTR)
			continue;
		if (sent <= 0)
			return false;
		buf += sent;
		len -= (u32)sent;
	}
	return true;
}

void
ts_set_recv_timeout(int fd, u32 timeout_ms)
{
#ifdef _WIN32
	DWORD ms = timeout_ms;	/* Winsock takes milliseconds, not a timeval */

	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &ms, sizeof(ms));
#else
	struct timeval tv = { .tv_sec = (time_t)(timeout_ms / 1000),
			      .tv_usec = (suseconds_t)(timeout_ms % 1000) * 1000 };

	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
#endif
}

bool
ts_recv_exact(int fd, u8* buf, u32 len, u32 timeout_ms)
{
	ts_set_recv_timeout(fd, timeout_ms);
	while (len > 0)
	{
		ssize_t got = recv(fd, buf, len, 0);

		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return false;
		buf += got;
		len -= (u32)got;
	}
	return true;
}

bool
ts_no_data(int fd, u32 timeout_ms)
{
	u64 deadline = (os_real_now_us() / 1000) + timeout_ms;

	while ((os_real_now_us() / 1000) < deadline)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };
		u64   now     = (os_real_now_us() / 1000);
		int   wait_ms = (int)(deadline - now);
		int   rc      = poll(&pfd, 1, wait_ms);

		if (rc < 0 && errno == EINTR)
			continue;
		if (rc <= 0)
			continue;
		if (pfd.revents & POLLIN)
		{
			u8    byte = 0;
			ssize_t got = read(fd, &byte, 1);

			if (got < 0 && errno == EINTR)
				continue;
			return false;
		}
		if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))
			return false;
	}
	return true;
}

bool
ts_wait_eof(int fd, u32 timeout_ms)
{
	u8 byte = 0;

	ts_set_recv_timeout(fd, timeout_ms);
	for (;;)
	{
		ssize_t got = recv(fd, &byte, 1, 0);

		if (got == 0)
			return true;
		if (got < 0 && errno == EINTR)
			continue;
		return false;
	}
}

/* Loopback helpers. */

size_t
ts_device_count(elk_t* ctx)
{
	elk_list_t	list = { 0 };

	return elk_list(ctx, ELK_OBJECT_DEVICE, NULL, &list) == ELK_OK ? list.count : 0;
}

const char*
ts_device_at(elk_t* ctx, size_t index)
{
	const char*	names[ELK_MAX_DEVICES];
	elk_list_t	list = { .names = names, .capacity = ELK_MAX_DEVICES };

	if (elk_list(ctx, ELK_OBJECT_DEVICE, NULL, &list) != ELK_OK ||
	    index >= list.count)
		return NULL;
	return names[index];
}

bool
ts_point_info_at(elk_t* ctx, const char* device, size_t index, elk_point_info_t* out)
{
	const char*	names[256];
	elk_list_t	list = { .names = names, .capacity = 256 };

	return elk_list(ctx, ELK_OBJECT_POINT, device, &list) == ELK_OK &&
	       index < list.count &&
	       out &&
	       elk_point_info(ctx, device, names[index], out) == ELK_OK;
}

bool
ts_point_at(elk_t* ctx, const char* device, size_t index, elk_point_t* out)
{
	elk_point_info_t info;

	if (!out ||
	    !ts_point_info_at(ctx, device, index, &info))
		return false;
	*out = info.point;
	return true;
}

size_t
ts_custom_fault_count(elk_t* ctx, const char* device)
{
	elk_list_t	list = { 0 };

	return elk_list(ctx, ELK_OBJECT_CUSTOM_FAULT, device, &list) == ELK_OK ? list.count : 0;
}

bool
ts_custom_fault_at(elk_t* ctx, const char* device, size_t index, elk_custom_fault_t* out)
{
	const char*	names[ELK_MAX_CUSTOM_FAULTS];
	elk_list_t	list = { .names = names, .capacity = ELK_MAX_CUSTOM_FAULTS };

	return elk_list(ctx, ELK_OBJECT_CUSTOM_FAULT, device, &list) == ELK_OK &&
	       index < list.count &&
	       out &&
	       elk_custom_fault_info(ctx, device, names[index], out) == ELK_OK;
}

/** @brief The name at @p index of an elk_list() of the kind (and scope), or NULL; the buffer holds 16. */
static const char*
list_at(elk_t* ctx, elk_object_kind_t kind, const char* of, size_t index)
{
	static const char*	names[16];
	elk_list_t		list = { .names = names, .capacity = 16 };

	if (elk_list(ctx, kind, of, &list) != ELK_OK ||
	    index >= list.count ||
	    index >= 16)
		return NULL;
	return names[index];
}

const char*
ts_endpoint_at(elk_t* ctx, size_t index)
{
	return list_at(ctx, ELK_OBJECT_ENDPOINT, NULL, index);
}

const char*
ts_device_endpoint_at(elk_t* ctx, const char* device, size_t index)
{
	return list_at(ctx, ELK_OBJECT_ENDPOINT, device, index);
}

const char*
ts_endpoint_device_at(elk_t* ctx, const char* endpoint, size_t index)
{
	return list_at(ctx, ELK_OBJECT_DEVICE, endpoint, index);
}

size_t
ts_remote_count(elk_t* ctx)
{
	elk_list_t	list = { 0 };

	return elk_list(ctx, ELK_OBJECT_REMOTE, NULL, &list) == ELK_OK ? list.count : 0;
}

elk_result_t
ts_remote_info_at(elk_t* ctx, size_t index, elk_remote_info_t* out)
{
	const char*	name = list_at(ctx, ELK_OBJECT_REMOTE, NULL, index);

	return name ? elk_remote_info(ctx, name, out) : ELK_ERR_INVALID;
}

elk_result_t
ts_health_at(elk_t* ctx, elk_object_kind_t kind, size_t index, elk_health_t* out)
{
	const char*	name = ctx ? list_at(ctx, kind, NULL, index) : NULL;

	return name ? elk_health(ctx, kind, name, out) : ELK_ERR_INVALID;
}

u16
ts_free_port(void)
{
	/* Tests run in parallel. A port from bind(0) is an ephemeral port, which any
	 * test's outgoing connection may take before the server binds it, so pick a
	 * random port below the usual ephemeral range (32768+) and check that it is
	 * free for both TCP and UDP. */
	static u32 state;

	if (state == 0)
		state = (u32)getpid() * 2654435761u ^ (u32)(os_real_now_us() / 1000);
	for (u32 attempt = 0; attempt < 200; attempt++)
	{
		struct sockaddr_in addr = { 0 };
		bool               free_port = true;
		u16                port;

		state = state * 1103515245u + 12345u;
		port  = (u16)(10000 + (state >> 8) % 22000);
		addr.sin_family      = AF_INET;
		addr.sin_port        = htons(port);
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		for (int type = 0; type < 2 && free_port; type++)
		{
			int fd = (int)socket(AF_INET, type == 0 ? SOCK_STREAM : SOCK_DGRAM, 0);

			free_port = fd >= 0 && bind(fd, (struct sockaddr*)&addr, sizeof(addr)) == 0;
			if (fd >= 0)
				close(fd);
		}
		if (free_port)
			return port;
	}
	return 0;
}

/* Closes the socket ts_refused_port() keeps bound for the test. */
static void
refused_port_close(void* fd)
{
	if (*(int*)fd >= 0)
		close(*(int*)fd);
	*(int*)fd = -1;
}

u16
ts_refused_port(void)
{
	/* A test has at most 32 DEFERs, so a ring of 32 slots never reuses a live one. */
	static int	fds[32];
	static u32	next;

	for (u32 attempt = 0; attempt < 20; attempt++)
	{
		struct sockaddr_in	addr = { 0 };
		u16			port = ts_free_port();
		int			fd   = (int)socket(AF_INET, SOCK_STREAM, 0);

		if (port == 0 || fd < 0)
		{
			if (fd >= 0)
				close(fd);
			return 0;
		}
		addr.sin_family      = AF_INET;
		addr.sin_port        = htons(port);
		addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
		if (bind(fd, (struct sockaddr*)&addr, sizeof(addr)) != 0)
		{
			close(fd);
			continue;	/* taken since ts_free_port() checked it */
		}
		fds[next % 32] = fd;
		vtest_defer(refused_port_close, &fds[next++ % 32], __LINE__);
		return port;
	}
	return 0;
}

bool
ts_ipv6_loopback_available(void)
{
	struct sockaddr_in6 addr = { 0 };
	int                 fd   = (int)socket(AF_INET6, SOCK_STREAM, 0);

	if (fd < 0)
		return false;
	addr.sin6_family = AF_INET6;
	addr.sin6_port   = 0;
	if (inet_pton(AF_INET6, "::1", &addr.sin6_addr) != 1 ||
	    bind(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0)
	{
		close(fd);
		return false;
	}
	close(fd);
	return true;
}

static int
connect_loopback(u16 port, int family, int type, u32 timeout_ms)
{
	int fd = (int)socket(family, type, 0);

	if (fd < 0)
		return -1;
	ts_set_recv_timeout(fd, timeout_ms);
#ifdef _WIN32
	{
		DWORD ms = timeout_ms;

		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &ms, sizeof(ms));
	}
#else
	{
		struct timeval tv = { .tv_sec = (time_t)(timeout_ms / 1000),
				      .tv_usec = (suseconds_t)(timeout_ms % 1000) * 1000 };

		setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
	}
#endif
	if (family == AF_INET)
	{
		struct sockaddr_in a = { 0 };

		a.sin_family = AF_INET;
		a.sin_port   = htons(port);
		inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
		if (connect(fd, (struct sockaddr*)&a, sizeof(a)) == 0)
			return fd;
	}
	else
	{
		struct sockaddr_in6 a = { 0 };

		a.sin6_family = AF_INET6;
		a.sin6_port   = htons(port);
		inet_pton(AF_INET6, "::1", &a.sin6_addr);
		if (connect(fd, (struct sockaddr*)&a, sizeof(a)) == 0)
			return fd;
	}
	close(fd);
	return -1;
}

int
ts_connect_loopback(u16 port, int family, u32 timeout_ms)
{
	int fd = connect_loopback(port, family, SOCK_STREAM, timeout_ms);

	/* Tests send frame fragments a few milliseconds apart. Without TCP_NODELAY, Nagle holds the
	 * second fragment until the first is acknowledged, and a BSD stack delays that ACK by 100 ms,
	 * which RTU framing reads as a frame gap (Linux acknowledges loopback segments at once). */
#ifndef _WIN32
	if (fd >= 0)
	{
		int yes = 1;

		(void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
	}
#endif
	return fd;
}

int
ts_udp_loopback(u16 port, int family, u32 timeout_ms)
{
	return connect_loopback(port, family, SOCK_DGRAM, timeout_ms);
}

s32
ts_udp_recv(int fd, u8* buf, u32 cap, u32 timeout_ms)
{
	ssize_t got;

	ts_set_recv_timeout(fd, timeout_ms);
	do
		got = recv(fd, buf, cap, 0);
	while (got < 0 && errno == EINTR);
	return got < 0 ? -1 : (s32)got;
}

bool
ts_udp_mbap_recv(int fd, u8 unit, u16 tid, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	u8  raw[MBAP_MAX_FRAME];
	s32 got = ts_udp_recv(fd, raw, sizeof(raw), timeout_ms);

	if (got < MBAP_HEADER_SIZE + 1 ||
	    !ts_mbap_reply_header(raw, unit, tid, pdu_len) ||
	    MBAP_HEADER_SIZE + *pdu_len != (u32)got)
		return false;
	memcpy(pdu, raw + MBAP_HEADER_SIZE, *pdu_len);
	return true;
}

/* Wire-frame helpers. */

u16
ts_next_tid(void)
{
	static u16 tid = 0;

	return ++tid;
}

u32
ts_mbap_encode(u8* frame, u8 unit, u16 tid, const u8* pdu, u32 pdu_len)
{
	mbap_header_t header = { .transaction = tid, .length = (u16)(pdu_len + 1), .unit = unit };

	mbap_encode(frame, &header);
	memcpy(frame + MBAP_HEADER_SIZE, pdu, pdu_len);
	return MBAP_HEADER_SIZE + pdu_len;
}

bool
ts_mbap_reply_header(const u8* raw, u8 unit, u16 tid, u32* pdu_len)
{
	mbap_header_t header = { 0 };

	mbap_decode(raw, &header);
	if (!mbap_is_valid(&header) || header.transaction != tid || header.unit != unit)
		return false;
	*pdu_len = header.length - 1;
	return true;
}

bool
ts_mbap_send(int fd, u8 unit, u16 tid, const u8* pdu, u32 pdu_len)
{
	u8 frame[MBAP_MAX_FRAME];

	ts_mbap_encode(frame, unit, tid, pdu, pdu_len);
	return ts_send_socket(fd, frame, MBAP_HEADER_SIZE + pdu_len);
}

bool
ts_mbap_recv(int fd, u8 unit, u16 tid, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	u8 raw[MBAP_HEADER_SIZE];

	if (!ts_recv_exact(fd, raw, sizeof(raw), timeout_ms))
		return false;
	if (!ts_mbap_reply_header(raw, unit, tid, pdu_len))
		return false;
	return ts_recv_exact(fd, pdu, *pdu_len, timeout_ms);
}

bool
ts_rtu_send(int fd, u8 addr, const u8* pdu, u32 pdu_len, bool on_socket)
{
	u8  frame[MODBUS_RTU_MAX_FRAME];
	u32 len = modbus_rtu_encode(frame, addr, pdu, pdu_len);

	return len > 0 && (on_socket ? ts_send_socket(fd, frame, len) : ts_send_fd(fd, frame, len));
}

bool
ts_rtu_recv(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms, bool on_socket)
{
	u8  frame[MODBUS_RTU_MAX_FRAME];
	u32 got = 0;

	if (!on_socket)
	{
		u64 deadline = (os_real_now_us() / 1000) + timeout_ms;

		while (got < sizeof(frame))
		{
			struct pollfd pfd = { .fd = fd, .events = POLLIN };
			u64   now = (os_real_now_us() / 1000);
			int   wait_ms;
			ssize_t n;
			const u8* out_pdu = NULL;
			u32 out_size = 0;
			u8 out_addr = 0;

			if (now >= deadline)
				return false;
			wait_ms = (int)(deadline - now);
			if (poll(&pfd, 1, wait_ms) <= 0)
				continue;
			if (!(pfd.revents & POLLIN))
			{
				if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))
					return false;
				continue;
			}
			n = read(fd, frame + got, sizeof(frame) - got);
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0)
				return false;
			got += (u32)n;
			if (got >= 4 && modbus_rtu_decode(frame, got, &out_addr, &out_pdu, &out_size))
			{
				*addr = out_addr;
				*pdu_len = out_size;
				memcpy(pdu, out_pdu, out_size);
				return true;
			}
		}
		return false;
	}

	while (got < sizeof(frame))
	{
		const u8* out_pdu = NULL;
		u32 out_size = 0;
		u8 out_addr = 0;

		if (!ts_recv_exact(fd, frame + got, 1, timeout_ms))
			return false;
		got++;
		if (got >= 4 && modbus_rtu_decode(frame, got, &out_addr, &out_pdu, &out_size))
		{
			*addr = out_addr;
			*pdu_len = out_size;
			memcpy(pdu, out_pdu, out_size);
			return true;
		}
	}
	return false;
}

bool
ts_ascii_send(int fd, u8 addr, const u8* pdu, u32 pdu_len, bool on_socket)
{
	u8  frame[MODBUS_ASCII_MAX_FRAME];
	u32 len = modbus_ascii_encode(frame, addr, pdu, pdu_len);

	return len > 0 && (on_socket ? ts_send_socket(fd, frame, len) : ts_send_fd(fd, frame, len));
}

bool
ts_ascii_recv_frame(int fd, u8* frame, u32* len, u32 timeout_ms, bool on_socket)
{
	u32 got = 0;

	if (!on_socket)
	{
		u64 deadline = (os_real_now_us() / 1000) + timeout_ms;

		while (got < MODBUS_ASCII_MAX_FRAME)
		{
			modbus_ascii_scan_t scan;
			u32 scan_len = 0;
			ssize_t n;
			struct pollfd pfd = { .fd = fd, .events = POLLIN };
			u64 now = (os_real_now_us() / 1000);
			int wait_ms;

			if (now >= deadline)
				return false;
			wait_ms = (int)(deadline - now);
			if (poll(&pfd, 1, wait_ms) <= 0)
				continue;
			if (!(pfd.revents & POLLIN))
			{
				if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL))
					return false;
				continue;
			}
			n = read(fd, frame + got, 1);
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0)
				return false;
			got++;
			scan = modbus_ascii_scan(frame, got, &scan_len);
			if (scan == MODBUS_ASCII_SCAN_FRAME)
			{
				*len = scan_len;
				return true;
			}
			if (scan == MODBUS_ASCII_SCAN_DISCARD)
				return false;
		}
		return false;
	}

	while (got < MODBUS_ASCII_MAX_FRAME)
	{
		modbus_ascii_scan_t scan;
		u32 scan_len = 0;

		if (!ts_recv_exact(fd, frame + got, 1, timeout_ms))
			return false;
		got++;
		scan = modbus_ascii_scan(frame, got, &scan_len);
		if (scan == MODBUS_ASCII_SCAN_FRAME)
		{
			*len = scan_len;
			return true;
		}
		if (scan == MODBUS_ASCII_SCAN_DISCARD)
			return false;
	}
	return false;
}

bool
ts_ascii_recv_response(int fd, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms, bool on_socket)
{
	u8 frame[MODBUS_ASCII_MAX_FRAME];
	u8 decoded[MODBUS_MAX_PDU + 2];
	const u8* body = NULL;
	u32 len = 0;

	if (!ts_ascii_recv_frame(fd, frame, &len, timeout_ms, on_socket))
		return false;
	if (!modbus_ascii_decode(frame, len, decoded, addr, &body, pdu_len))
		return false;
	memcpy(pdu, body, *pdu_len);
	return true;
}

/* Buffered multi-frame receive for byte-stream fixtures that may coalesce replies. */
bool
ts_ascii_recv_frames(int fd, u32 expected, u8* addrs, u8 (*pdus)[MODBUS_MAX_PDU],
		     u32* lens, u32 timeout_ms)
{
	u8  buf[MODBUS_ASCII_MAX_FRAME * 4];
	u32 got = 0;
	u32 frames = 0;
	u64 deadline = (os_real_now_us() / 1000) + timeout_ms;

	while (frames < expected)
	{
		modbus_ascii_scan_t scan;
		u32 len = 0;

		scan = modbus_ascii_scan(buf, got, &len);
		if (scan == MODBUS_ASCII_SCAN_FRAME)
		{
			u8 decoded[MODBUS_MAX_PDU + 2];
			u8 addr = 0;
			const u8* pdu = NULL;
			u32 pdu_len = 0;

			if (!modbus_ascii_decode(buf, len, decoded, &addr, &pdu, &pdu_len))
				return false;
			addrs[frames] = addr;
			lens[frames] = pdu_len;
			memcpy(pdus[frames], pdu, pdu_len);
			frames++;
			memmove(buf, buf + len, got - len);
			got -= len;
			continue;
		}
		if (scan == MODBUS_ASCII_SCAN_DISCARD)
		{
			memmove(buf, buf + len, got - len);
			got -= len;
			continue;
		}
		if (got == sizeof(buf))
			return false;
		{
			u64 now = (os_real_now_us() / 1000);
			struct pollfd pfd = { .fd = fd, .events = POLLIN };
			int wait_ms;
			int rc;
			ssize_t n;

			if (now >= deadline)
				return false;
			wait_ms = (int)(deadline - now);
			rc = poll(&pfd, 1, wait_ms);
			if (rc < 0 && errno == EINTR)
				continue;
			if (rc <= 0)
				continue;
			if (pfd.revents & (POLLERR | POLLNVAL | POLLHUP))
				return false;
			if (!(pfd.revents & POLLIN))
				continue;
			n = read(fd, buf + got, sizeof(buf) - got);
			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0)
				return false;
			got += (u32)n;
		}
	}
	return true;
}

void
ts_defer_destroy(void* ctx)
{
	elk_t** p = ctx;

	if (*p) {
		elk_destroy(*p);
		*p = NULL;
	}
}

void
ts_defer_client_close(void* client)
{
	elk_client_t** p = client;

	if (*p) {
		elk_client_close(*p);
		*p = NULL;
	}
}

void
ts_defer_mailbox_destroy(void* mailbox)
{
	elk_mailbox_t** p = mailbox;

	if (*p) {
		elk_mailbox_destroy(*p);
		*p = NULL;
	}
}

void
ts_defer_close_fd(void* fd)
{
	int* p = fd;

	if (*p >= 0) {
		close(*p);
		*p = -1;
	}
}

void
ts_defer_server_cleanup(void* server)
{
	ts_server_cleanup(server);
}

void
ts_defer_arena_release(void* arena)
{
	arena_t** p = arena;

	if (*p) {
		arena_release(*p);
		*p = NULL;
	}
}

void
ts_defer_unlink(void* path)
{
	if (((char*)path)[0])
		unlink(path);
}

/* A test has at most 32 DEFERs, so a ring of 32 slots never reuses a live one. */
void
ts_defer_remove(const char* path)
{
	static char	slots[32][256];
	static unsigned	next;
	char*		slot = slots[next++ % 32];

	snprintf(slot, sizeof(slots[0]), "%s", path ? path : "");
	vtest_defer(ts_defer_unlink, slot, __LINE__);
}

/* Network-mode fixtures */

bool
ts_listener_start(ts_server_t* s, const char* mode, const char* bind, int family,
		  const char* tmpl, const char* options, const char* devices)
{
	const char* bin = ts_elk_bin();
	char	    config[2048];
	char*	    argv[3];
	int	    n;

	vtest_defer(ts_defer_server_cleanup, s, __LINE__);	/* the server outlives this helper */
	s->probe_port   = ts_free_port();
	s->probe_family = family;
	if (s->probe_port == 0)
		return false;
	n = snprintf(config, sizeof(config), "(endpoint \"ep\" %s (port %u) (address \"%s\"))\n%s\n",
		     ts_endpoint_text(mode, options), s->probe_port, bind, devices);
	if (n <= 0 || (size_t)n >= sizeof(config) || !ts_write_config(s, tmpl, config))
		return false;
	argv[0] = (char*)(bin ? bin : "./elk");
	argv[1] = s->config;
	argv[2] = NULL;
	return ts_server_start(s, argv);
}

bool
ts_listener_stop(ts_server_t* s)
{
	bool ok = ts_server_stop(s);

	s->probe_port = 0;
	return ok;
}

/* Devices */

device_t*
ts_make_device(arena_t* arena, u8 unit, space_kind_t space, u32 address, u16 value)
{
	device_t*	dev = device_new(arena, 0);
	point_t		p   = { 0 };

	if (!dev)
		return NULL;
	dev->unit_id = unit;
	strcpy(dev->name, "test");
	p.space = space;
	p.address = address;
	p.type = VT_U16;
	p.kind = POINT_STATIC;
	p.static_value = (f64)value;
	p.readable = true;
	return device_add_point(dev, &p) == NULL ? dev : NULL;
}

const char*
ts_point_name(elk_modbus_space_t space, uint32_t address)
{
	static const char*	tables[] = { "none", "coil", "discrete", "input", "holding" };
	static char		names[16][32];
	static unsigned		next;
	char*			name = names[next++ % 16];

	snprintf(name, sizeof(names[0]), "%s-%u", (unsigned)space < 5 ? tables[space] : "table", address);
	return name;
}

bool
ts_add_u16_points(elk_t* ctx, const char* device, elk_modbus_space_t space, u32 count, u16 base)
{
	for (u32 i = 0; i < count; i++)
	{
		elk_point_t p = { .name = ts_point_name(space, i), .ids[0] = ELK_MODBUS_POINT(space, i), .type = ELK_TYPE_U16, .value.as_u16 = base + i };

		if (elk_device_add_point(ctx, device, &p) != ELK_OK)
			return false;
	}
	return true;
}

/** @brief The number an elk_value_t holds, as a double. */
static double
value_number(const elk_value_t* value)
{
	switch (value->type)
	{
		case ELK_TYPE_BOOL: { return value->value.as_bool ? 1.0 : 0.0; } break;
		case ELK_TYPE_U16: { return value->value.as_u16; } break;
		case ELK_TYPE_S16: { return value->value.as_s16; } break;
		case ELK_TYPE_U32: { return value->value.as_u32; } break;
		case ELK_TYPE_S32: { return value->value.as_s32; } break;
		case ELK_TYPE_F32: { return value->value.as_f32; } break;
		case ELK_TYPE_U64: { return (double)value->value.as_u64; } break;
		case ELK_TYPE_S64: { return (double)value->value.as_s64; } break;
		case ELK_TYPE_F64: { return value->value.as_f64; } break;
		default: return 0.0;
	}
}

elk_result_t
ts_set_hook(elk_t* ctx, const char* device, const char* point, elk_hook_phase_t phase,
	    elk_hook_fn fn, void* user)
{
	elk_hook_t hook = { .device = device, .point = point, .phase = phase, .fn = fn, .user = user };

	return elk_set_hook(ctx, &hook);
}

elk_result_t
ts_set_access_hook(elk_t* ctx, const char* device, elk_hook_fn fn, void* user)
{
	elk_result_t result = ts_set_hook(ctx, device, NULL, ELK_HOOK_BEFORE_READ, fn, user);

	return result == ELK_OK ? ts_set_hook(ctx, device, NULL, ELK_HOOK_BEFORE_WRITE, fn, user) : result;
}

const char*
ts_find_point(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address)
{
	elk_point_t	point;

	for (uint32_t i = 0; ts_point_at(ctx, device, i, &point); i++)
	{
		if (point.ids[0].space == space &&
		    point.ids[0].address == address)
			return point.name;
	}
	return NULL;
}

elk_result_t
ts_get_number(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double* out)
{
	elk_value_t	value = { 0 };
	elk_result_t	result = elk_device_read(ctx, device, ts_find_point(ctx, device, space, address), &value);

	if (result == ELK_OK)
		*out = value_number(&value);
	return result;
}

elk_result_t
ts_set_number(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, double value)
{
	elk_value_t	in = ELK_F64(value);

	return elk_device_write(ctx, device, ts_find_point(ctx, device, space, address), &in, ELK_WRITE_HOST_OWNED);
}

elk_result_t
ts_get_point_number(elk_t* ctx, const char* device, const char* name, double* out)
{
	elk_value_t	value = { 0 };
	elk_result_t	result = elk_device_read(ctx, device, name, &value);

	if (result == ELK_OK)
		*out = value_number(&value);
	return result;
}

elk_result_t
ts_set_point_number(elk_t* ctx, const char* device, const char* name, double value)
{
	elk_value_t	in = ELK_F64(value);

	return elk_device_write(ctx, device, name, &in, ELK_WRITE_HOST_OWNED);
}

elk_result_t
ts_get_text(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, char* out, size_t size)
{
	elk_value_t	value = { .type = ELK_TYPE_STRING, .text = out, .text_capacity = size };
	elk_result_t	result = elk_device_read(ctx, device, ts_find_point(ctx, device, space, address), &value);

	return result == ELK_OK && value.type != ELK_TYPE_STRING ? ELK_ERR_INVALID : result;
}

elk_result_t
ts_set_text(elk_t* ctx, const char* device, elk_modbus_space_t space, uint32_t address, const char* text)
{
	elk_value_t	in = ELK_TEXT(text);

	return elk_device_write(ctx, device, ts_find_point(ctx, device, space, address), &in, ELK_WRITE_HOST_OWNED);
}

static const struct
{
	const char*	name;
	elk_link_t	link;
	elk_framing_t	framing;
} TRANSPORTS[TS_TRANSPORT_COUNT] = {
#define TS_TRANSPORT_ROW(constant, name, link, framing) [constant] = { name, link, framing },
	TS_TRANSPORTS(TS_TRANSPORT_ROW)
#undef TS_TRANSPORT_ROW
};

const char*
ts_transport_name(ts_transport_t transport)
{
	return TRANSPORTS[transport].name;
}

elk_link_t
ts_transport_link(ts_transport_t transport)
{
	return TRANSPORTS[transport].link;
}

elk_framing_t
ts_transport_framing(ts_transport_t transport)
{
	return TRANSPORTS[transport].framing;
}

ts_transport_t
ts_transport_of(elk_link_t link, elk_framing_t framing)
{
	for (u32 i = 0; i < TS_TRANSPORT_COUNT; i++)
	{
		if (TRANSPORTS[i].link == link &&
		    TRANSPORTS[i].framing == framing)
			return (ts_transport_t)i;
	}
	return TS_TCP;
}

static bool
transport_from_text(const char* name, ts_transport_t* out)
{
	for (u32 i = 0; i < TS_TRANSPORT_COUNT; i++)
	{
		if (strcmp(TRANSPORTS[i].name, name) != 0)
			continue;
		*out = (ts_transport_t)i;
		return true;
	}
	return false;
}

const char*
ts_transport_forms(const char* name)
{
	static char	ring[4][96];
	static u32	next;
	char*		out = ring[next++ % 4];
	ts_transport_t	transport;
	elk_link_t	link;
	elk_framing_t	framing;
	u32		used = 0;

	out[0] = '\0';
	if (!transport_from_text(name, &transport))
		return name;	/* not a transport: let the config reject it */
	link    = ts_transport_link(transport);
	framing = ts_transport_framing(transport);
	if (link != ELK_LINK_TCP)
		used += (u32)snprintf(out + used, sizeof(ring[0]) - used, "(link %s)", elk_link_name(link));
	if (framing != ELK_FRAMING_MODBUS_MBAP)
		used += (u32)snprintf(out + used, sizeof(ring[0]) - used, "%s(%s %s)", used ? " " : "",
				      framing == ELK_FRAMING_MQTT ? "mqtt" : "modbus",
				      framing == ELK_FRAMING_MQTT ? "" : elk_framing_name(framing));
	return out;
}

const char*
ts_endpoint_text(const char* name, const char* options)
{
	static char	ring[4][512];
	static u32	next;
	char*		out = ring[next++ % 4];
	char		inside[256] = "";
	char		rest[256] = "";
	ts_transport_t	transport;
	bool		known = transport_from_text(name, &transport);
	bool		tcp = known && ts_transport_link(transport) == ELK_LINK_TCP;
	bool		rtu = known && ts_transport_framing(transport) == ELK_FRAMING_MODBUS_RTU;
	const char*	forms = ts_transport_forms(name);
	u32		depth = 0;
	u32		inside_len = 0;
	u32		rest_len = 0;

	for (const char* p = options ? options : ""; *p; )
	{
		const char*	start;
		const char*	end;
		bool		moved;

		while (*p == ' ')
			p++;
		if (*p != '(')
			break;
		start = p;
		depth = 0;
		for (end = p; *end; end++)
		{
			depth += *end == '(';
			depth -= *end == ')';
			if (depth == 0)
				break;
		}
		end += *end ? 1 : 0;
		moved = rtu &&
			(strncmp(start, "(frame-gap-ms", 13) == 0 ||
			 strncmp(start, "(strict-t15", 11) == 0 ||
			 strncmp(start, "(char-timing", 12) == 0 ||
			 strncmp(start, "(broadcast-execute", 18) == 0 ||
			 (tcp && strncmp(start, "(baud", 5) == 0));
		if (moved)
			inside_len += (u32)snprintf(inside + inside_len, sizeof(inside) - inside_len, " %.*s", (int)(end - start), start);
		else
			rest_len += (u32)snprintf(rest + rest_len, sizeof(rest) - rest_len, " %.*s", (int)(end - start), start);
		p = end;
	}
	if (inside_len)
	{
		/* forms ends with "(modbus rtu)": put the moved settings before its closing bracket */
		size_t	n = strlen(forms);

		snprintf(out, sizeof(ring[0]), "%.*s%s)%s", (int)(n - 1), forms, inside, rest);
	}
	else
		snprintf(out, sizeof(ring[0]), "%s%s", forms, rest);
	return out;
}

const char*
ts_elk_bin(void)
{
	const char* bin = getenv("ELK_BIN");

	return bin ? bin : "./elk";
}

bool
ts_pump_until_readable(elk_t* ctx, int fd)
{
	u64 deadline = (os_real_now_us() / 1000) + 2000;

	while ((os_real_now_us() / 1000) < deadline)
	{
		struct pollfd pfd = { .fd = fd, .events = POLLIN };

		(void)elk_step(ctx, 1);
		if (poll(&pfd, 1, 0) > 0)
			return true;
	}
	return false;
}

bool
ts_http_request(u16 port, const char* request, void (*step)(void*), void* arg, char* out, u32 cap)
{
	int	fd = ts_connect_loopback(port, AF_INET, 1000);
	u32	len = 0;
	u64	deadline = (os_real_now_us() / 1000) + 2000;

	if (fd < 0)
		return false;
	if (send(fd, request, strlen(request), MSG_NOSIGNAL) != (ssize_t)strlen(request))
	{
		close(fd);
		return false;
	}
	while ((os_real_now_us() / 1000) < deadline && len + 1 < cap)
	{
		struct pollfd	pfd = { .fd = fd, .events = POLLIN };
		ssize_t		got;

		if (step)
			step(arg);
		if (poll(&pfd, 1, step ? 0 : 5) <= 0)
			continue;
		got = recv(fd, out + len, cap - 1 - len, 0);
		if (got <= 0)
			break;
		len += (u32)got;
	}
	out[len] = '\0';
	close(fd);
	return len > 0;
}

static void
ts_step_ctx(void* ctx)
{
	(void)elk_step(ctx, 5);
}

bool
ts_http_get(elk_t* ctx, u16 port, const char* path, char* out, u32 cap)
{
	char request[128];

	snprintf(request, sizeof(request), "GET %s HTTP/1.1\r\nHost: 127.0.0.1\r\n\r\n", path);
	return ts_http_request(port, request, ctx ? ts_step_ctx : NULL, ctx, out, cap);
}

static void*
ts_stepper_thread(void* arg)
{
	ts_stepper_t* s = arg;

	while (!atomic_load(&s->stop))
		(void)elk_step(s->ctx, s->step_ms);
	return NULL;
}

bool
ts_stepper_start(ts_stepper_t* s, elk_t* ctx, u32 step_ms)
{
	s->ctx     = ctx;
	s->step_ms = step_ms;
	atomic_store(&s->stop, false);
	s->running = pthread_create(&s->thread, NULL, ts_stepper_thread, s) == 0;
	return s->running;
}

void
ts_stepper_stop(void* arg)
{
	ts_stepper_t* s = arg;

	if (!s->running)
		return;
	atomic_store(&s->stop, true);
	pthread_join(s->thread, NULL);
	s->running = false;
}

elk_client_t*
ts_client_open(ts_transport_t transport, u16 port, u32 timeout_ms, u32 retries)
{
	elk_client_options_t	o      = { 0 };
	elk_client_t*		client = NULL;

	ts_client_transport(&o, transport);
	o.link.tcp.port = port;
	o.timeout_ms    = timeout_ms;
	o.retries       = retries;
	elk_client_open(&o, &client);
	return client;
}

#if defined(__linux__)
bool
ts_process_cpu_ms(pid_t pid, u64* out_ms)
{
	char		path[64];
	FILE*		f;
	long		utime = 0;
	long		stime = 0;
	long		ticks;

	if (!out_ms || pid <= 0)
		return false;
	snprintf(path, sizeof(path), "/proc/%ld/stat", (long)pid);
	f = fopen(path, "r");
	if (!f)
		return false;
	/* comm may contain spaces; scan after last ')' */
	{
		int	c;
		int	depth = 0;

		while ((c = fgetc(f)) != EOF)
		{
			if (c == '(') depth++;
			if (c == ')')
			{
				depth--;
				if (depth <= 0) break;
			}
		}
		if (c == EOF)
		{
			fclose(f);
			return false;
		}
	}
	if (fscanf(f,
		   " %*c %*d %*d %*d %*d %*d %*u %*u %*u %*u %*u %ld %ld",
		   &utime, &stime) != 2)
	{
		fclose(f);
		return false;
	}
	fclose(f);
	ticks = sysconf(_SC_CLK_TCK);
	if (ticks <= 0)
		return false;
	*out_ms = (u64)(utime + stime) * 1000ULL / (u64)ticks;
	return true;
}
#else
/* No /proc: read the CPU time from ps (`[[H:]M:]SS[.hh]`). */
bool
ts_process_cpu_ms(pid_t pid, u64* out_ms)
{
	char	cmd[64];
	char	line[64];
	FILE*	f;
	u64	secs = 0;
	u64	cur = 0;
	u64	frac_ms = 0;
	u64	unit = 100;
	bool	seen = false;
	bool	frac = false;

	if (!out_ms || pid <= 0)
		return false;
	snprintf(cmd, sizeof(cmd), "ps -o time= -p %ld", (long)pid);
	f = popen(cmd, "r");
	if (!f)
		return false;
	if (!fgets(line, sizeof(line), f))
	{
		pclose(f);
		return false;
	}
	pclose(f);
	for (const char* c = line; *c; c++)
	{
		if (*c >= '0' && *c <= '9')
		{
			seen = true;
			if (frac)
			{
				frac_ms += (u64)(*c - '0') * unit;
				unit /= 10;
			}
			else
				cur = cur * 10 + (u64)(*c - '0');
		}
		else if (*c == ':')
		{
			secs = (secs + cur) * 60;
			cur = 0;
		}
		else if (*c == '.')
			frac = true;
	}
	if (!seen)
		return false;
	*out_ms = (secs + cur) * 1000 + frac_ms;
	return true;
}
#endif

#ifndef _WIN32
bool
ts_child_start(ts_child_t* child, void (*run)(int fd, void* arg), void* arg)
{
	int fds[2] = { -1, -1 };

	child->pid = -1;
	child->fd  = -1;
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) < 0)
		return false;
	child->pid = fork();
	if (child->pid < 0)
	{
		close(fds[0]);
		close(fds[1]);
		return false;
	}
	if (child->pid == 0)
	{
		close(fds[0]);
		run(fds[1], arg);
		close(fds[1]);
		_exit(0);
	}
	close(fds[1]);
	child->fd = fds[0];
	return true;
}

bool
ts_child_stop(ts_child_t* child)
{
	int	status = 0;
	bool	ok = true;

	if (child->fd >= 0)
	{
		close(child->fd);
		child->fd = -1;
	}
	if (child->pid > 0)
	{
		for (u32 i = 0; i < 100; i++)
		{
			pid_t done = waitpid(child->pid, &status, WNOHANG);

			if (done == child->pid)
			{
				ok = WIFEXITED(status) ? WEXITSTATUS(status) == 0 : WIFSIGNALED(status);
				child->pid = -1;
				return ok;
			}
			usleep(10000);
		}
		kill(child->pid, SIGTERM);
		waitpid(child->pid, &status, 0);
		ok = WIFEXITED(status) ? WEXITSTATUS(status) == 0 : WIFSIGNALED(status);
		child->pid = -1;
	}
	return ok;
}

void
ts_defer_child_stop(void* child)
{
	(void)ts_child_stop(child);
}

void
ts_defer_child_kill(void* arg)
{
	ts_child_t* child = arg;

	if (child->pid > 0)
	{
		int status = 0;

		if (child->fd >= 0)
			close(child->fd);
		if (waitpid(child->pid, &status, WNOHANG) == 0)
		{
			kill(child->pid, SIGKILL);
			waitpid(child->pid, &status, 0);
		}
	}
	child->pid = -1;
	child->fd  = -1;
}
#endif

bool
ts_rtu_recv_buf(int fd, u8* buf, u32* got, u8* addr, u8* pdu, u32* pdu_len, u32 timeout_ms)
{
	u64	deadline = (os_real_now_us() / 1000) + timeout_ms;

	while (*got < MODBUS_RTU_MAX_FRAME)
	{
		struct pollfd	pfd = { .fd = fd, .events = POLLIN };
		u64		now = (os_real_now_us() / 1000);
		int		wait_ms;
		ssize_t		n;
		const u8*	out_pdu = NULL;
		u32		out_size = 0;
		u8		out_addr = 0;

		for (u32 try_len = 4; try_len <= *got; try_len++)
		{
			if (modbus_rtu_decode(buf, try_len, &out_addr, &out_pdu, &out_size))
			{
				*addr = out_addr;
				*pdu_len = out_size;
				memcpy(pdu, out_pdu, out_size);
				memmove(buf, buf + try_len, *got - try_len);
				*got -= try_len;
				return true;
			}
		}

		if (now >= deadline)
			return false;
		wait_ms = (int)(deadline - now);
		if (poll(&pfd, 1, wait_ms) <= 0)
			continue;
		if (!(pfd.revents & (POLLIN | POLLHUP)))
		{
			if (pfd.revents & (POLLERR | POLLNVAL))
				return false;
			continue;
		}
		n = read(fd, buf + *got, MODBUS_RTU_MAX_FRAME - *got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		*got += (u32)n;
	}
	return false;
}

void
ts_settle(elk_t* ctx)
{
	/* A few steps with a real wait of 1 ms each: bytes on their way to the context arrive. */
	for (u32 i = 0; i < 3; i++)
		(void)elk_step(ctx, 1);
}

void
ts_clock_run(elk_t* ctx, u32 us)
{
	while (us)
	{
		u32 slice = us < 500 ? us : 500;

		os_clock_advance_us(slice);
		(void)elk_step(ctx, 0);
		us -= slice;
	}
}

bool
ts_line_start(ts_line_t* line, elk_framing_t framing, elk_modbus_endpoint_options_t modbus, u32 units)
{
	elk_endpoint_t	options = { .name = "line", .framing = framing, .seed = 1, .modbus = modbus };
	int		fds[2];

	os_clock_fake();
	if (socketpair(AF_UNIX, SOCK_STREAM, 0, fds) < 0)
		return false;
	line->fd        = fds[0];
	line->server_fd = fds[1];
	line->open      = true;
	options.link.kind  = ELK_LINK_FD;
	options.link.fd.fd = line->server_fd;
	if (elk_create(&line->ctx) != ELK_OK)
		return false;
	for (u32 i = 0; i < units; i++)
	{
		char		name[16];
		elk_device_t	device = { .name = name, .ids = { ELK_MODBUS_UNIT(i + 1) } };

		snprintf(name, sizeof(name), "unit-%u", i + 1);
		if (elk_add_device(line->ctx, &device) != ELK_OK ||
		    elk_device_add_endpoint(line->ctx, name, "line") != ELK_OK)
			return false;
	}
	return elk_add_endpoint(line->ctx, &options) == ELK_OK;
}

bool
ts_line_holding(ts_line_t* line, u32 unit, u32 count, u16 value)
{
	char name[16];

	snprintf(name, sizeof(name), "unit-%u", unit);
	for (u32 i = 0; i < count; i++)
	{
		if (!ts_add_point(line->ctx, name, ELK_MODBUS_HOLDING, i, value + i))
			return false;
	}
	return true;
}

void
ts_line_stop(void* arg)
{
	ts_line_t* line = arg;

	elk_destroy(line->ctx);
	line->ctx = NULL;
	if (line->open)
	{
		close(line->fd);
		close(line->server_fd);
		line->open = false;
	}
	os_clock_real();
}
