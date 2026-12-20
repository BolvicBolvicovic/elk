# Logging, shutdown, lifetimes and threading in C and Python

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

```python
lines = []
elk.set_log_level("debug")
elk.set_log_format("json")
elk.set_log_sink(lambda level, message: lines.append((level.name, message)))
plc.holding(SETPOINT, 2)
elk.set_log_sink(None)                  # back to stderr
elk.set_log_format("text")
elk.set_log_level("warn")
request = [json.loads(m) for _, m in lines if '"event":"request"' in m]
keys = ("event", "fc", "result", "link", "framing", "unit")
print("a request logged as JSON:", json.dumps({k: request[-1][k] for k in keys}, sort_keys=True))
```

```text
a request logged as JSON: {"event": "request", "fc": 3, "result": "ok", "link": "tcp", "framing": "mbap", "unit": 1}
```

In Python the calls are \ref elk::core::set_log_sink "set_log_sink()" (a callable that receives the level and the message; `None` goes back to stderr), \ref elk::core::set_log_level "set_log_level()" and \ref elk::core::set_log_format "set_log_format()". They change the log of the whole process, not one context, and a sink is called on the thread that logs (the endpoint thread while an endpoint is started), so keep it short. The JSON line also carries the peer, a timestamp, the latency and the faults that fired.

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

In Python \ref elk::core::Endpoint::metrics "Endpoint.metrics()" returns the same Prometheus text. A test can assert on the counters ("my logger polled the input registers once a second"):

```python
for line in endpoint.metrics().splitlines():
    if line.split(" ")[0] in ('elk_requests_total{fc="3"}', 'elk_requests_total{fc="5"}'):
        print(line)
```

```text
elk_requests_total{fc="3"} 6
elk_requests_total{fc="5"} 2
```

See the [metrics reference](../observability/metrics/metrics.md) for the names.

## Runtime control

`http_control` in the endpoint options turns on the [runtime control API](../observability/api/control-api.md) (the HTTP endpoint must be on too: `http_address` and `http_port`). Another process, or the test itself, can then read and write values and inject faults while the endpoint runs. Here a Python test makes the station answer exception 06 (busy) to find out what its client does, then clears the fault (`options` are the endpoint options):

```python
base = f"http://127.0.0.1:{options.http_port}"
urllib.request.urlopen(urllib.request.Request(
    base + "/api/devices/1/faults/error", data=b'{"code": 6}', method="PUT"), timeout=2)
try:
    plc.holding(SETPOINT, 2)
except ModbusException as exc:
    print("with the fault injected:", exc)
urllib.request.urlopen(urllib.request.Request(
    base + "/api/devices/1/faults/error", method="DELETE"), timeout=2)
```

```text
with the fault injected: function 0x03 failed with exception 06
```

The calls of the library change a device from inside the process (`Device.set_fault()` in Python sets the same faults); the HTTP API is for other processes. It has no authentication, so keep it on loopback. `http_ui` serves the [web UI](../observability/web-ui.md) on the same endpoint, handy to watch the station while a test runs.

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

```python
endpoint.close()
ctx.close()          # endpoints first; closing twice is safe
```

In Python the context managers do this: leaving `with ctx.serve(...).start() as endpoint:` closes the endpoint, and leaving `with elk.Context() as ctx:` closes the context (endpoints first). \ref elk::core::Endpoint::stop "Endpoint.stop()" is the C `elk_stop_endpoint()` and joins the background thread; `Endpoint.close()` and `Context.close()` stop and join every thread first, then free the C memory. After `Context.close()` the devices and endpoints raise `ElkError("context is closed")`, so stop your own threads (a model thread, for example) *before* closing the context. The package installs no signal handlers: a script that should stop on Ctrl-C catches `KeyboardInterrupt` in the main thread and leaves its `with` blocks.

@ref elk_remove_endpoint "elk_remove_endpoint()" closes the transport and frees its id. Client connections are dropped, a file descriptor we passed in stays open, and its id can be used again by the next create. @ref elk_destroy "elk_destroy()" closes every endpoint still open and releases all the memory, devices included. Both accept NULL.

## Restarting an endpoint

```c
elk_endpoint_restart(ctx, endpoint, NULL);                                   /* clients reconnect, counters stay */
elk_endpoint_restart(ctx, endpoint, &(elk_restart_options_t){ .reset = true });  /* a fresh history too */
```

```python
endpoint.restart()               # clients reconnect, counters stay
endpoint.restart(reset=True)     # a fresh history as well
```

In Python a thread that `stop()` joined is not started again by `restart()`, so call `start()` after it; a running thread keeps stepping and holds the context lock between steps, so the restart waits for the step in progress. If the port cannot be opened again it raises `ElkError` and the endpoint stays closed, in the state `STOPPED`.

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

The `user` pointers we register are ours: they must outlive the hook or sink. In Python the package keeps the hooks, sinks and function callbacks you install alive for as long as they are set, so you need not hold a reference yourself; a hook is not part of a config, and goes away with its device or endpoint.

### Handles in Python

The C memory of a context lives until `Context.close()`. The Python objects (`Device`, `Endpoint`) are handles that raise `ElkError` once their context is closed. `Context.remove_device()` is the one earlier release: it removes a device that no open endpoint serves, and its `Device` handle raises `ElkError` afterwards. A fallible call raises \ref elk::core::ElkError "ElkError", carrying the status code and the message of the C library (`elk_last_error`).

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

### Threads in Python

The package takes one re-entrant Python lock per context in every method of a \ref elk::core::Context "Context", \ref elk::core::Device "Device" and \ref elk::core::Endpoint "Endpoint", on top of the C lock. It also guards the package's own state (closed handles, hook registries, the background thread). You do not manage that lock; you only need to know who holds it when. A live simulation ticks on its own thread while clients are served; the `start()` method of the tutorial's `Process` starts such a thread, which calls `tick()` every 50 ms with the real time elapsed times `speed`:

```python
def start(self, speed=1.0, period=0.05):
    def loop():
        last = time.monotonic()
        while not self._stop.wait(period):
            now = time.monotonic()
            self.tick((now - last) * speed)
            last = now
    self._stop.clear()
    self.thread = threading.Thread(target=loop, name="process", daemon=True)
    self.thread.start()
```

`speed` stretches simulated time (600 means ten simulated minutes per real second). The model calls the device from its thread while the endpoint thread answers clients; that is safe because both go through the context lock. The example puts the station in auto mode, lets the thread run until the pump starts, then switches the mode off over Modbus:

```python
plc.write("holding", MODE, "u16", [AUTO])
process.start(speed=600.0)          # ten simulated minutes per second
wait_for(lambda: plc.discrete(RUNNING)[0] == 1)
print("auto mode: pump running =", bool(plc.discrete(RUNNING)[0]))
plc.write("holding", MODE, "u16", [OFF])
wait_for(lambda: plc.discrete(RUNNING)[0] == 0)
process.stop()
print("mode off: pump running =", bool(plc.discrete(RUNNING)[0]))
```

```text
auto mode: pump running = True
mode off: pump running = False
```

Who runs where:

- \ref elk::core::Endpoint::start "Endpoint.start()" runs a background thread that steps the endpoint every 10 ms under the context lock, and releases it between steps. While it runs, any Python thread may read and write device values; a call waits for the current step, at most about 10 ms when the endpoint is idle.
- \ref elk::core::Endpoint::run "Endpoint.run()" is the same loop on the calling thread, and blocks until `stop()`.
- \ref elk::core::Endpoint::step "Endpoint.step()" does one poll iteration for a loop of your own, for example a single-threaded test that interleaves client calls and `step()`.
- The hooks, point callbacks and the log sink run on the thread that steps the endpoint, with the lock held. The lock is reentrant, so a hook may call the methods of its device, but it must be short and must not wait for another thread that wants the context.
- \ref elk::core::probe "probe()" blocks the caller and takes no lock, so it works while a started endpoint runs. It cannot probe an endpoint that the same thread steps.
- Your own model thread is another caller like any other: it holds the lock for the duration of each call, not between them.

## Where next

A program that stops cleanly is ready to be shipped. These pages cover what the program reads, where it runs and how to see it:

- [Config reference](../config/format.md) for what `elk_load_config()` reads (and what a program does instead with [hooks](library-hooks.md): [machines and actions in code](library-device.md#machines-and-actions-in-code)), and [profiles](../profiles/using-profiles.md) to load with `elk_load_config`.
- [Transports](../transports/transports.md) for the serial, PTY and fd modes, and [TLS](../transports/transport-tls.md) to serve Modbus TCP over TLS from `elk_endpoint_t`.
- [Observability](../observability/logs.md) for the log fields, `/metrics` and the control API.
- [Pumping station tutorial](../tutorial/tutorial-start.md), with the same program in config, C and Python.
- [Tutorial step 8: Stop it and ship it](../tutorial/tutorial-ship.md).
- \ref core.py "Python API reference"
