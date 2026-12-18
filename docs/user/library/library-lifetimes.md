# Logging, shutdown, lifetimes and threading in C

In this chapter we route the library's log lines, read metrics, stop cleanly on Ctrl-C, and learn which thread may touch what. At the end your program can start, run and stop without leaking a thread or a socket.

## Logging

Logging is process-wide. By default the library writes timestamped `INFO` and `WARN` lines to stderr. Three calls change that:

- @ref elk_set_log_sink "elk_set_log_sink()" sends each line to a function instead. The function is called synchronously on the thread that logs, and the message is truncated to 1023 bytes and valid only during the call.
- @ref elk_set_log_level "elk_set_log_level()" drops lines below a level. `DEBUG` adds one line per request.
- @ref elk_set_log_format "elk_set_log_format()" switches to one JSON object per line. A sink then receives the whole object as its message.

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

`main()` registers it with `elk_set_log_sink(log_sink, NULL)`. The second argument is the `user` pointer, unused here. A harness uses the sink to put the simulator's lines into its own log, or to fail a test on a warning. The program prints the count at the end when it is not zero. `--verbose` sets `ELK_LOG_DEBUG`:

```text
  [elk info] listening on 127.0.0.1:41347 (3 devices). Ctrl-C to stop.
  [elk info] stopped
```

## Metrics

@ref elk_endpoint_metrics "elk_endpoint_metrics()" renders the endpoint's counters in the Prometheus text format, the same text the HTTP endpoint serves on `/metrics`, for a host that exports metrics itself. Counters start at zero when the endpoint is created. 32 KiB is enough for 16 devices. The [metrics reference](../observability/metrics/metrics.md) describes each one.

The program prints the metrics of the endpoint before it exits, in `print_metrics()`. The self-test run shows these lines; the run quoted here used `--unit 10`:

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

The library installs no signal handlers unless asked. For a console program, @ref elk_stop_on_signals "elk_stop_on_signals()" does what `main.c` does: SIGINT and SIGTERM call @ref elk_stop "elk_stop()" on the context stored in a slot we own, and SIGPIPE is ignored.

It is process-wide, so we call it once, and the slot must stay valid for the life of the process. The handler does nothing while the slot is NULL. So we may install it early, and store the context in the slot once it exists.

The tutorial program keeps the context in a global that the signal handler reads. It installs the handler, and stores the context once the endpoint is created (the last line is the end of the endpoint creation in [serving from C](library-serve.md#check-then-create)):

```c
static elk_t* volatile g_ctx;
...
elk_stop_on_signals(&g_ctx);
...
g_ctx = ctx;
```

@ref elk_stop "elk_stop()" is async-signal-safe and may come from another thread. The next `elk_step` returns `ELK_STOPPED`, and the loop of the tutorial ends. Let's press Ctrl-C while the example runs:

```text
level 2.25 m, pump ON, events 9, client writes 0 ok / 0 refused
^C
stopping
metrics:
  elk_requests_total{fc="8"} 1
  elk_connections_total 1
```

If we install our own handler instead, we have it call `elk_stop()` on the context.

## Shutting down

When the loop ends, `main()` jumps to its `done:` label, which error paths use too. It clears the slot, then closes in order (`endpoint` may be NULL, and `ctx` is the context):

```c
done:
	g_ctx = NULL;
	elk_remove_endpoint(ctx, endpoint);
	elk_destroy(ctx);
```

@ref elk_remove_endpoint "elk_remove_endpoint()" closes the transport and frees its id. Client connections are dropped, a file descriptor we passed in stays open, and its id can be used again by the next create. @ref elk_destroy "elk_destroy()" closes every endpoint still open and releases all the memory, devices included. Both accept NULL.

## Restarting an endpoint

```c
elk_endpoint_restart(ctx, endpoint, NULL);                                   /* clients reconnect, counters stay */
elk_endpoint_restart(ctx, endpoint, &(elk_restart_options_t){ .reset = true });  /* a fresh history too */
```

@ref elk_endpoint_restart "elk_endpoint_restart()" closes the endpoint and opens it again with the options it was created with: the clients are dropped, and the same address and port listen again (a port 0 request keeps the port the OS picked). It also revives an endpoint that was stopped. The faults, hooks and devices stay. `/metrics` counters and the state history stay too, unless `reset` is set, and a [state hook](library-remotes.md#hearing-about-a-change) hears `up` to `stopped` and back to `up`.

The options struct is zero-initialised: a zero field is the default, so `NULL` and `{0}` mean the same. If the port cannot be opened again (another program took it), the call returns the error, the endpoint stays closed in the state `stopped`, and we call it again or remove the endpoint. Like removing an endpoint, it must not run while another thread is in a step that waits on this endpoint: we call it from the stepping thread between steps, or stop and join that thread first.

## Lifetimes

Five rules say what lives how long.

### No `malloc`

Memory is an `mmap`-backed arena owned by the context.

- A device is addressed by its name, and the name is valid until @ref elk_remove_device "elk_remove_device()" or `elk_destroy()`. A removed name is refused (`ELK_ERR_INVALID`) until a device takes it again, and the next @ref elk_add_device "elk_add_device()" reuses the memory of a removed device. Only the strings that the points of a removed device copied stay in the arena until `elk_destroy()`.
- An endpoint name is valid until `elk_remove_endpoint()` or `elk_destroy()`; the string `elk_list()` returns for it is borrowed from the endpoint and lives as long.

### One arena for the context, its devices and all its endpoints

Endpoints are not given arenas of their own. A device can be served by several endpoints, so it must outlive each of them, and one arena per context keeps that rule trivial.

The cost is that a closed endpoint's slot is reused, but its arena memory only returns at `elk_destroy()`. For a host that needs memory back, we create one context per independent group of endpoints and destroy it as a whole.

Two running endpoints therefore share the devices' lifetime, and `elk_remove_endpoint()` on one never touches the other or the devices. A device is removed only when no open endpoint serves it, so we remove the endpoints first. A remote is removed with @ref elk_remove_remote "elk_remove_remote()" once no device uses it.

### Strings

Strings we pass in (paths, address, TLS files, names, string-point text) are copied during the call, and we free them afterwards. Strings the library returns are borrowed, and must not be freed or modified. They are those of @ref elk_version "elk_version()", @ref elk_endpoint_pty_name "elk_endpoint_pty_name()", the names in @ref elk_device_info "elk_device_info()" and the description that @ref elk_load_config "elk_load_config()" returns (it lives as long as the context that read the config).

### Errors

A fallible call reports failure one way only. It returns an @ref elk_result_t "elk_result_t" (`ELK_OK` or the reason), and a constructor hands its object back through the last parameter, set to NULL on failure.

The text of the most recent failure is kept by the context: @ref elk_last_error "elk_last_error(ctx)", valid until the next failing call on that context. A successful call leaves it unchanged. @ref elk_create "elk_create()", @ref elk_modbus_probe "elk_modbus_probe()" and @ref elk_client_open "elk_client_open()" have no context, so their text is kept per thread: `elk_last_error(NULL)`.

Plain accessors that cannot fail with valid handles (counts, `*_at` lookups, defaults) return their value directly.

The codes are the same for the whole library. An endpoint, a client, the probe and the frame decoder all return `ELK_ERR_IO`, `ELK_ERR_TIMEOUT` and so on for the same causes. We handle the codes we expect and leave the rest to a `default` case. @ref ELK_RESULTS "ELK_RESULTS" lists the codes, so `#define NAME(code) [code] = #code,` and `static const char* const names[] = { ELK_RESULTS(NAME) };` give the constants' names for a log or a bug report.

### Hooks and sinks

The `user` pointers we register are ours: they must outlive the hook or sink.

## Threading

### Thread-safe per context

Every call that takes a context, one of its devices or one of its endpoints holds one recursive lock of that context while it runs. So any thread may call them at any time. One thread can run @ref elk_run "elk_run()" (or loop on `elk_step()`) while others call `elk_device_write()`, `elk_device_read()` or `elk_device_add_point()` on the same devices.

A step releases the lock while it waits for I/O and holds it while it answers requests, so a host call waits at most for the request being served. Different contexts are independent.

### Callbacks hold the lock

The access and written hooks, the point callbacks, the frame and connection hooks and the function callbacks run on the thread that steps the endpoint, with the lock held. The lock is recursive, so they may call `elk_device_*` on the same context. They must not block, and they must not wait for another thread that wants the context, because that thread waits for the lock the hook or callback holds.

### No lock for stopping the context

@ref elk_stop "elk_stop()" and the signal helper only set a flag, and take no lock. They are async-signal-safe and may come from any thread or a signal handler. A step that is waiting for I/O notices the flag within one second (sooner when a request arrives or a timer is due), and then `elk_step()` returns `ELK_STOPPED`.

### Not covered

- @ref elk_endpoint_restart "elk_endpoint_restart()", @ref elk_destroy "elk_destroy()" and @ref elk_remove_endpoint "elk_remove_endpoint()" change or free what other threads may be using. We stop the endpoint, wait for the thread that steps it (join it), and only then close.
- A client is used by one thread at a time. We use one client per thread to talk in parallel (see [the client](library-client.md#threads-and-the-server)).
- The message of `elk_last_error(ctx)` is shared by the threads of a context, so another thread's failure can replace it before we read it. The return code is always ours.
- Log level, format and sink are process-wide. We set them before starting threads.
- @ref elk_modbus_probe "elk_modbus_probe()" blocks, so we call it from another thread or process, as in [serving from C](library-serve.md#check-that-it-answers).
- A log sink is called on whichever thread logs, so we make it safe for the threads that step endpoints.

### Why always on

There is no build or runtime switch. An uncontended lock costs tens of nanoseconds, against microseconds to milliseconds for the I/O of every request. An option would only add API surface and a mode in which a second thread silently corrupts a device.

The [Python package](../python/python-lifetimes.md#threads-and-locks) adds its own lock per context on top, and an optional stepping thread.

## Where next

A program that stops cleanly is ready to be shipped. These pages cover what the program reads, where it runs and how to see it:

- [Config reference](../config/format.md) for what `elk_load_config()` reads (and what a program does instead with [hooks](library-hooks.md): [machines and actions in code](library-device.md#machines-and-actions-in-code)), and [profiles](../profiles/using-profiles.md) to load with `elk_load_config`.
- [Transports](../transports/transports.md) for the serial, PTY and fd modes, and [TLS](../transports/transport-tls.md) to serve Modbus TCP over TLS from `elk_endpoint_options_t`.
- [Observability](../observability/logs.md) for the log fields, `/metrics` and the control API.
- [Pumping station tutorial](../tutorial/tutorial-start.md), with the same program in config, C and Python.
