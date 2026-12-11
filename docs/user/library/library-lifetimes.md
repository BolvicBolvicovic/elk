# Logging, shutdown, lifetimes and threading in C

Route the library's log lines, read metrics, stop cleanly on Ctrl-C, and know which thread may touch what.

## Logging

Logging is process-wide. By default the library writes timestamped `INFO` and `WARN` lines to stderr. @ref elk_set_log_sink "elk_set_log_sink()" sends each line to a function instead, synchronously on the thread that logs (truncated to 1023 bytes, valid only during the call); @ref elk_set_log_level "elk_set_log_level()" drops lines below a level (`DEBUG` adds one line per request) and @ref elk_set_log_format "elk_set_log_format()" switches to one JSON object per line, in which case a sink receives the whole object as its message.

The tutorial program installs a sink that prefixes each line and counts warnings in a global, `g_warnings`:

```c
static void
log_sink(void* user, elk_log_level_t level, const char* message)
{
	(void)user;
	if (level >= ELK_LOG_WARN)
		g_warnings++;
	fprintf(stderr, "  [elk %s] %s\n", ..., message);
}
...
elk_set_log_sink(log_sink, NULL);
```

`main()` registers it with `elk_set_log_sink(log_sink, NULL)` (the second argument is the `user` pointer, unused here). A harness uses the sink to put the simulator's lines into its own log, or to fail a test on a warning. The program prints the count at the end when it is not zero. `--verbose` sets `ELK_LOG_DEBUG`:

```text
  [elk info] listening on 127.0.0.1:41347 (3 devices). Ctrl-C to stop.
  [elk info] stopped
```

## Metrics

@ref elk_endpoint_metrics "elk_endpoint_metrics()" renders the endpoint's counters in the Prometheus text format, the same text the HTTP endpoint serves on `/metrics`, for a host that exports metrics itself. Counters start at zero when the endpoint is created; 32 KiB is enough for 16 devices. The program prints the metrics of the endpoint before it exits (`print_metrics()`; the self-test run shows these lines, the run quoted here used `--unit 10`) (see the [metrics reference](../observability/metrics/metrics.md)):

```text
metrics:
  elk_requests_total{fc="2"} 2
  elk_requests_total{fc="3"} 3
  elk_requests_total{fc="4"} 1
  elk_requests_total{fc="5"} 1
  elk_requests_total{fc="6"} 4
  elk_requests_total{fc="8"} 2
  elk_requests_total{fc="16"} 3
  elk_requests_total{fc="20"} 1
  elk_requests_total{fc="24"} 1
  elk_requests_total{fc="65"} 2
  elk_connections_total 3
  elk_device_exceptions_total{unit="10",code="2"} 1
  elk_device_exceptions_total{unit="10",code="3"} 1
```

The exceptions the tutorial program's self-test answers are counted like any exception the simulator answers: one `02` (the write to the read-only site name) and one `03` (the unknown status block). A test can assert on them instead of parsing logs.

## Stopping on signals

The library installs no signal handlers unless asked. For a console program, @ref elk_stop_on_signals "elk_stop_on_signals()" does what `main.c` does: SIGINT and SIGTERM stop the endpoint stored in a slot you own, and SIGPIPE is ignored. It is process-wide, so call it once, and the slot must stay valid for the life of the process. The handler does nothing while the slot is NULL, so install it before creating the endpoint and store the endpoint afterwards:

The program keeps the endpoint in a global that the signal handler reads, installs the handler before the endpoint exists and stores the endpoint once it is created (the second snippet is the end of the endpoint creation in [serving from C](library-serve.md#check-then-create)):

```c
static elk_endpoint_t* volatile g_server;
...
elk_stop_on_signals(&g_server);
...
g_server = endpoint;
```

@ref elk_endpoint_stop "elk_endpoint_stop()" is async-signal-safe and may come from another thread: the next `elk_endpoint_step` returns `ELK_STEP_DONE` and the loop of the tutorial ends. Press Ctrl-C while the example runs:

```text
level 2.25 m, pump ON, events 9, client writes 0 ok / 0 refused
^C
stopping
metrics:
  elk_requests_total{fc="8"} 1
  elk_connections_total 1
```

If you install your own handler instead, have it call `elk_endpoint_stop()` on the endpoint.

## Shutting down

When the loop ends, `main()` jumps to its `done:` label (which error paths use too), clears the slot, then closes in order (`endpoint` may be NULL, `ctx` is the context):

```c
done:
	g_server = NULL;
	elk_remove_endpoint(endpoint);
	elk_destroy(ctx);
```

@ref elk_remove_endpoint "elk_remove_endpoint()" closes the transport and releases the handle: client connections are dropped, a file descriptor you passed in stays open, and the slot is reused by the next create. @ref elk_destroy "elk_destroy()" closes every endpoint still open and releases all the memory, devices included; both accept NULL.

## Lifetimes

- **No `malloc`.** Memory is an `mmap`-backed arena owned by the context. A `elk_device_t*` stays valid until @ref elk_remove_device "elk_remove_device()" or `elk_destroy()`; the next @ref elk_add_device "elk_add_device()" reuses the memory of a removed device and may return the same address, so a removed pointer must not be used again. Only the strings that the points of a removed device copied stay in the arena until `elk_destroy()`. A `elk_endpoint_t*` is valid until `elk_remove_endpoint()` or `elk_destroy()`.
- **One arena for the context, its devices and all its endpoints.** Endpoints are not given arenas of their own: a device can be served by several endpoints, so it must outlive each of them, and one arena per context keeps that rule trivial. The cost is that a closed endpoint's slot is reused but its arena memory only returns at `elk_destroy()`; for a host that needs memory back, create one context per independent group of endpoints and destroy it as a whole. Two running endpoints therefore share the devices' lifetime, and `elk_remove_endpoint()` on one never touches the other or the devices. A device is removed only when no open endpoint serves it, so remove the endpoints first; a remote is removed with @ref elk_remove_remote "elk_remove_remote()" once no device uses it.
- **Strings.** Strings you pass in (paths, address, TLS files, names, string-point text) are copied during the call; free them afterwards. Strings the library returns (@ref elk_version "elk_version()", @ref elk_endpoint_pty_name "elk_endpoint_pty_name()", the names in @ref elk_device_info "elk_device_info()", the options of @ref elk_config_endpoint_options "elk_config_endpoint_options()") are borrowed and must not be freed or modified.
- **Errors.** A fallible call reports failure one way only: it returns a @ref elk_result_t "elk_result_t" (`ELK_OK` or the reason), and a constructor hands its object back through the last parameter, set to NULL on failure. The text of the most recent failure is kept by the context: @ref elk_last_error "elk_last_error(ctx)" (valid until the next failing call on that context). A successful call leaves it unchanged. @ref elk_create "elk_create()", @ref elk_probe "elk_probe()" and @ref elk_client_open "elk_client_open()" have no context, so their text is kept per thread: `elk_last_error(NULL)`. Plain accessors that cannot fail with valid handles (counts, `*_at` lookups, defaults) return their value directly. The codes are the same for the whole library (an endpoint, a client, the probe and the frame decoder all return `ELK_ERR_IO`, `ELK_ERR_TIMEOUT`, ... for the same causes): handle the codes you expect and leave the rest to a `default` case. @ref elk_result_name "elk_result_name()" gives the constant's name for a log or a bug report.
- **Hooks and sinks.** The `user` pointers you register are yours: they must outlive the hook or sink.

## Threading

- **Thread-safe per context.** Every call that takes a context, one of its devices or one of its endpoints holds one recursive lock of that context while it runs, so any thread may call them at any time: one thread can run @ref elk_endpoint_run "elk_endpoint_run()" (or loop on `elk_endpoint_step()`) while others call `elk_device_set_value()`, `elk_device_get_value()` or `elk_device_add_point()` on the same devices. A step releases the lock while it waits for I/O and holds it while it answers requests, so a host call waits at most for the request being served. Different contexts are independent.
- **Callbacks hold the lock.** The access and written hooks, the point callbacks, the frame and connection hooks and the function-code callbacks run on the thread that steps the endpoint with the lock held. The lock is recursive, so they may call `elk_device_*` on the same context, but they must not block or wait for another thread that wants the context (that thread waits for the lock the hook or callback holds).
- **No lock for stopping.** @ref elk_endpoint_stop "elk_endpoint_stop()", @ref elk_stop "elk_stop()" and the signal helpers only set a flag, so they are async-signal-safe and may come from any thread or a signal handler. A step that is waiting for I/O notices the flag within one second (sooner when a request arrives or a timer is due), then `elk_endpoint_step()` returns `ELK_STEP_DONE`.
- **Not covered.** @ref elk_destroy "elk_destroy()" and @ref elk_remove_endpoint "elk_remove_endpoint()" free what other threads may be using: stop the endpoint, wait for the thread that steps it (join it), then close. A client is used by one thread at a time (one client per thread to talk in parallel, see [the client](library-client.md#threads-and-the-server)). The message of `elk_last_error(ctx)` is shared by the threads of a context, so another thread's failure can replace it before you read it; the return code is always yours. Log level, format and sink are process-wide: set them before starting threads.
- **Why always on.** There is no build or runtime switch. An uncontended lock costs tens of nanoseconds, against microseconds to milliseconds for the I/O of every request, so an option would only add API surface and a mode in which a second thread silently corrupts a device.
- @ref elk_probe "elk_probe()" blocks, so call it from another thread or process, as in [serving from C](library-serve.md#check-that-it-answers).
- Logging is process-wide: a sink is called on whichever thread logs, so make it safe for the threads that step endpoints.

The [Python package](../python/python-lifetimes.md#threads-and-locks) adds its own lock per context on top and an optional stepping thread.

## Where next

- [Config reference](../config/format.md) for what `elk_load_config()` reads (and what a program does instead with [hooks](library-hooks.md): [machines and actions in code](library-device.md#machines-and-actions-in-code)), and [profiles](../profiles/using-profiles.md) to load with `elk_load_config`.
- [Transports](../transports/transports.md) for the serial, PTY and fd modes, and [TLS](../transports/transport-tls.md) to serve Modbus TCP over TLS from `elk_endpoint_options_t`.
- [Observability](../observability/logs.md) for the log fields, `/metrics` and the control API.
- [Pumping station tutorial](../tutorial/tutorial-start.md), with the same program in config, C and Python.
