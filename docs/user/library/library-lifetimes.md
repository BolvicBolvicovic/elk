# Logging, shutdown, lifetimes and threading in C

Route the library's log lines, read metrics, stop cleanly on Ctrl-C, and know which thread may touch what.

## Logging

Logging is process-wide. By default the library writes timestamped `INFO` and `WARN` lines to stderr. @ref mogbus_set_log_sink "mogbus_set_log_sink()" sends each line to a function instead, synchronously on the thread that logs (truncated to 1023 bytes, valid only during the call); @ref mogbus_set_log_level "mogbus_set_log_level()" drops lines below a level (`DEBUG` adds one line per request) and @ref mogbus_set_log_format "mogbus_set_log_format()" switches to one JSON object per line, in which case a sink receives the whole object as its message.

The tutorial program installs a sink that prefixes each line and counts warnings in a global, `g_warnings`:

```c
static void
log_sink(void* user, mogbus_log_level_t level, const char* message)
{
	(void)user;
	if (level >= MOGBUS_LOG_WARN)
		g_warnings++;
	fprintf(stderr, "  [mogbus %s] %s\n", ..., message);
}
...
mogbus_set_log_sink(log_sink, NULL);
```

`main()` registers it with `mogbus_set_log_sink(log_sink, NULL)` (the second argument is the `user` pointer, unused here). A harness uses the sink to put the simulator's lines into its own log, or to fail a test on a warning. The program prints the count at the end when it is not zero. `--verbose` sets `MOGBUS_LOG_DEBUG`:

```text
  [mogbus info] listening on 127.0.0.1:41347 (3 devices). Ctrl-C to stop.
  [mogbus info] stopped
```

## Metrics

@ref mogbus_server_metrics "mogbus_server_metrics()" renders the server's counters in the Prometheus text format, the same text the HTTP endpoint serves on `/metrics`, for a host that exports metrics itself. Counters start at zero when the server is created; 32 KiB is enough for 16 devices. The program prints the metrics of the server before it exits (`print_metrics()`; the self-test run shows these lines, the run quoted here used `--unit 10`) (see the [metrics reference](../observability/metrics/metrics.md)):

```text
metrics:
  mogbus_requests_total{fc="3"} 2
  mogbus_requests_total{fc="5"} 2
  mogbus_requests_total{fc="16"} 3
  mogbus_requests_total{fc="20"} 1
  mogbus_requests_total{fc="21"} 1
  mogbus_requests_total{fc="24"} 1
  mogbus_connections_total 3
  mogbus_device_exceptions_total{unit="10",code="1"} 1
  mogbus_device_exceptions_total{unit="10",code="3"} 2
  mogbus_device_exceptions_total{unit="10",code="4"} 1
```

The vetoes of the [guard step](../tutorial/tutorial-guard.md) are counted like any exception the simulator answers: one `01` (event log write), two `03` (setpoint 9.0 and mode 7) and one `04` (coil while off). A test can assert on them instead of parsing logs.

## Stopping on signals

The library installs no signal handlers unless asked. For a console program, @ref mogbus_stop_on_signals "mogbus_stop_on_signals()" does what `main.c` does: SIGINT and SIGTERM stop the server stored in a slot you own, and SIGPIPE is ignored. It is process-wide, so call it once, and the slot must stay valid for the life of the process. The handler does nothing while the slot is NULL, so install it before creating the server and store the server afterwards:

The program keeps the server in a global that the signal handler reads, installs the handler before the server exists and stores the server once it is created (the second snippet is the end of the server creation in [serving from C](library-serve.md#check-then-create)):

```c
static mogbus_server_t* volatile g_server;
...
mogbus_stop_on_signals(&g_server);
...
g_server = server;
```

@ref mogbus_server_stop "mogbus_server_stop()" is async-signal-safe and may come from another thread: the next `mogbus_server_step` returns `MOGBUS_STEP_DONE` and the loop of the tutorial ends. Press Ctrl-C while the example runs:

```text
level 2.25 m, pump ON, events 9, client writes 0 ok / 0 refused
^C
stopping
metrics:
  mogbus_requests_total{fc="8"} 1
  mogbus_connections_total 1
```

If you install your own handler instead, have it call `mogbus_server_stop()` on the server.

## Shutting down

When the loop ends, `main()` jumps to its `done:` label (which error paths use too), clears the slot, then closes in order (`server` may be NULL, `ctx` is the context):

```c
done:
	g_server = NULL;
	mogbus_server_close(server);
	mogbus_destroy(ctx);
```

@ref mogbus_server_close "mogbus_server_close()" closes the transport and releases the handle: client connections are dropped, a file descriptor you passed in stays open, and the slot is reused by the next create. @ref mogbus_destroy "mogbus_destroy()" closes every server still open and releases all the memory, devices included; both accept NULL.

## Lifetimes

- **No `malloc`.** Memory is an `mmap`-backed arena owned by the context. Devices live until `mogbus_destroy()` (there is no per-device removal), so a `mogbus_device_t*` stays valid until then. A `mogbus_server_t*` is valid until `mogbus_server_close()` or `mogbus_destroy()`.
- **One arena for the context, its devices and all its servers.** Servers are not given arenas of their own: a device can be served by several servers, so it must outlive each of them, and one arena per context keeps that rule trivial. The cost is that a closed server's slot is reused but its arena memory only returns at `mogbus_destroy()`; for a host that needs memory back, create one context per independent group of servers and destroy it as a whole. Two running servers therefore share the devices' lifetime, and `mogbus_server_close()` on one never touches the other or the devices.
- **Strings.** Strings you pass in (paths, bind address, TLS files, names, string-point text) are copied during the call; free them afterwards. Strings the library returns (@ref mogbus_version "mogbus_version()", @ref mogbus_server_pty_name "mogbus_server_pty_name()", the names in @ref mogbus_device_info "mogbus_device_info()", the options of @ref mogbus_config_server_options "mogbus_config_server_options()") are borrowed and must not be freed or modified.
- **Errors.** A fallible call reports failure one way only: it returns a @ref mogbus_result_t "mogbus_result_t" (`MOGBUS_OK` or the reason), and a constructor hands its object back through the last parameter, set to NULL on failure. The text of the most recent failure is kept by the context: @ref mogbus_last_error "mogbus_last_error(ctx)" (valid until the next failing call on that context). A successful call leaves it unchanged. @ref mogbus_create "mogbus_create()", @ref mogbus_probe "mogbus_probe()" and @ref mogbus_client_open "mogbus_client_open()" have no context, so their text is kept per thread: `mogbus_last_error(NULL)`. Plain accessors that cannot fail with valid handles (counts, `*_at` lookups, defaults) return their value directly. The codes are the same for the whole library (a server, a client, the probe and the frame decoder all return `MOGBUS_ERR_IO`, `MOGBUS_ERR_TIMEOUT`, ... for the same causes): handle the codes you expect and leave the rest to a `default` case. @ref mogbus_result_name "mogbus_result_name()" gives the constant's name for a log or a bug report.
- **Hooks and sinks.** The `user` pointers you register are yours: they must outlive the hook or sink.

## Threading

- **Thread-safe per context.** Every call that takes a context, one of its devices or one of its servers holds one recursive lock of that context while it runs, so any thread may call them at any time: one thread can run @ref mogbus_server_run "mogbus_server_run()" (or loop on `mogbus_server_step()`) while others call `mogbus_device_set_value()`, `mogbus_device_get_value()` or `mogbus_device_add_point()` on the same devices. A step releases the lock while it waits for I/O and holds it while it answers requests, so a host call waits at most for the request being served. Different contexts are independent.
- **Callbacks hold the lock.** The access, written, frame and function-code hooks run on the thread that steps the server with the lock held. The lock is recursive, so they may call `mogbus_device_*` on the same context, but they must not block or wait for another thread that wants the context (that thread waits for the lock the hook holds).
- **No lock for stopping.** @ref mogbus_server_stop "mogbus_server_stop()", @ref mogbus_stop "mogbus_stop()" and the signal helpers only set a flag, so they are async-signal-safe and may come from any thread or a signal handler. A step that is waiting for I/O notices the flag within one second (sooner when a request arrives or a timer is due), then `mogbus_server_step()` returns `MOGBUS_STEP_DONE`.
- **Not covered.** @ref mogbus_destroy "mogbus_destroy()" and @ref mogbus_server_close "mogbus_server_close()" free what other threads may be using: stop the server, wait for the thread that steps it (join it), then close. A client is used by one thread at a time (one client per thread to talk in parallel, see [the client](library-client.md#threads-and-the-server)). The message of `mogbus_last_error(ctx)` is shared by the threads of a context, so another thread's failure can replace it before you read it; the return code is always yours. Log level, format and sink are process-wide: set them before starting threads.
- **Why always on.** There is no build or runtime switch. An uncontended lock costs tens of nanoseconds, against microseconds to milliseconds for the I/O of every request, so an option would only add API surface and a mode in which a second thread silently corrupts a device.
- @ref mogbus_probe "mogbus_probe()" blocks, so call it from another thread or process, as in [serving from C](library-serve.md#check-that-it-answers).
- Logging is process-wide: a sink is called on whichever thread logs, so make it safe for the threads that step servers.

The [Python package](../python/python-lifetimes.md#threads-and-locks) adds its own lock per context on top and an optional stepping thread.

## Where next

- [Config reference](../config/format.md) for what `mogbus_load_config()` reads (and what a program does instead with [hooks](library-hooks.md): [machines and actions in code](library-device.md#machines-and-actions-in-code)), and [profiles](../profiles/using-profiles.md) to load with `mogbus_load_config`.
- [Transports](../transports/transports.md) for the serial, PTY and fd modes, and [TLS](../transports/transport-tls.md) to serve Modbus TCP over TLS from `mogbus_server_options_t`.
- [Observability](../observability/logs.md) for the log fields, `/metrics` and the control API.
- [Pumping station tutorial](../tutorial/tutorial-start.md), with the same program in config, C and Python.
