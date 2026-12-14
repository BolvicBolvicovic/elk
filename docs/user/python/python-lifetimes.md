# Logs, control, threads and lifetimes in Python

In this chapter we see what our client does to the station through logs, metrics and the runtime control API. We run the process model on its own thread beside the endpoint, and learn who holds the lock and how to close cleanly.

## Logs

The library logs every Modbus request at the debug level. We take the lines with a *sink*: a callable that receives the level and the message instead of stderr. With the JSON format the message is one JSON object, which a test can parse.

The example turns the log on, makes one request with its client `plc`, then restores the defaults and parses the line:

```python
lines = []
elk.set_log_level("debug")
elk.set_log_format("json")
elk.set_log_sink(lambda level, message: lines.append((level.name, message)))
plc.holding(SETPOINT, 2)
elk.set_log_sink(None)
elk.set_log_format("text")
elk.set_log_level("warn")
request = [json.loads(m) for _, m in lines if '"event":"request"' in m]
keys = ("event", "fc", "result", "transport", "unit")
print("a request logged as JSON:", json.dumps({k: request[-1][k] for k in keys}, sort_keys=True))
```

```text
a request logged as JSON: {"event": "request", "fc": 3, "result": "ok", "transport": "tcp", "unit": 1}
```

The line also carries the peer, a timestamp, the latency and the faults that fired.

\ref elk::core::set_log_sink "set_log_sink()" with `None` goes back to stderr. The library writes its start-up lines there, and the tests of the example silence them with level `"off"`.

\ref elk::core::set_log_level "set_log_level()", \ref elk::core::set_log_format "set_log_format()" and `set_log_sink()` change the log of the whole process, not one context. A sink is called on the thread that logs (the endpoint thread while an endpoint is started), so we keep it short and do not block.

## Metrics

\ref elk::core::Endpoint::metrics "Endpoint.metrics()" returns the Prometheus text of the endpoint: requests per function code, exceptions, connections, bytes. It is the same text that `/metrics` serves on the HTTP endpoint the example enabled when serving.

With `endpoint` the started endpoint, the example prints two counters:

```python
for line in endpoint.metrics().splitlines():
    if line.split(" ")[0] in ('elk_requests_total{fc="3"}', 'elk_requests_total{fc="5"}'):
        print(line)
```

```text
elk_requests_total{fc="3"} 6
elk_requests_total{fc="5"} 2
```

A test can assert on those counters ("my logger polled the input registers once a second"). See the [metrics reference](../observability/metrics/metrics.md) for the names.

## Runtime control

`http_control=True` in \ref elk::core::EndpointOptions "EndpointOptions" turns on the [runtime control API](../observability/api/control-api.md). The HTTP endpoint must be on too, which the endpoint options of the example do with `http_address` and `http_port`. Another process, or the test itself, can then read and write values and inject faults while the endpoint runs.

Here the test makes the station answer exception 06 (busy) to find out what its client does, then clears the fault (`options` are the endpoint options of the example):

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

The Python calls change a device from inside the process (`Device.set_fault()` sets the same faults). The HTTP API is for other processes.

The control API has no authentication, so we keep it on loopback. `http_ui=True` serves the [web UI](../observability/web-ui.md) on the same endpoint, handy to watch the station while a test runs.

## Threads and locks

The C library is thread-safe per context (see the [C threading rules](../library/library-lifetimes.md#threading)). The package still takes one re-entrant Python lock per context in every method of a \ref elk::core::Context "Context", \ref elk::core::Device "Device" and \ref elk::core::Endpoint "Endpoint". It also guards the package's own state: closed handles, hook registries, the background thread. We do not manage that lock ourselves. We only need to know who holds it when.

So far the example moved time by calling `tick()` itself. A live simulation ticks on its own thread while clients are being served. The `start()` method of `Process` starts such a thread, which calls `tick()` every 50 ms with the real time elapsed times `speed`:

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

`speed` stretches simulated time (600 means ten simulated minutes per real second), which keeps demonstrations and tests short.

The model calls the device from its thread while the endpoint thread answers clients. That is safe because both go through the context lock.

The example puts the station in auto mode, lets the thread run until the pump starts (`wait_for()` polls a condition for up to three seconds), then switches the mode off over Modbus:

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

- \ref elk::core::Endpoint::start "Endpoint.start()" runs a background thread that steps the endpoint every 10 ms under the context lock, and releases it between steps. While it runs, any Python thread may read and write device values. A call waits for the current step, at most about 10 ms when the endpoint is idle.
- \ref elk::core::Endpoint::run "Endpoint.run()" is the same loop on the calling thread, and blocks until `stop()`. `run(exclusive=True)` calls the C `elk_endpoint_run()` and holds the lock for the whole run, so nothing else can touch the context.
- \ref elk::core::Endpoint::step "Endpoint.step()" does one poll iteration for a loop of our own, for example a single-threaded test that interleaves client calls and `step()`.
- The **hooks and point callbacks** and the **log sink** run on the thread that steps the endpoint, with the lock held. The lock is reentrant, so a hook or callback may call the methods of its device. Both must be short, and must not wait for another thread that wants the context.
- \ref elk::core::probe "probe()" blocks the caller and takes no lock, so it works while a started endpoint runs. It cannot probe an endpoint that the same thread steps.
- Our own model thread (as above) is another caller like any other: it holds the lock for the duration of each call, not between them.

## Shutdown

- \ref elk::core::Endpoint::stop "Endpoint.stop()" takes no lock (it is the C `elk_endpoint_stop()`) and joins the background thread. \ref elk::core::Endpoint::close "Endpoint.close()" and \ref elk::core::Context::close "Context.close()" stop and join every thread first, then free the C memory. Closing twice is safe.
- After `Context.close()`, its devices and endpoints raise `ElkError("context is closed")`. So we stop our own threads (the model above) *before* closing the context. The example ends with `endpoint.close()` and `ctx.close()` after stopping the process thread.
- The context managers do this for us. Leaving `with ctx.serve(...).start() as endpoint:` closes the endpoint, and leaving `with elk.Context() as ctx:` closes the context (endpoints first).
- The package installs no signal handlers. A script that should stop on Ctrl-C catches `KeyboardInterrupt` in the main thread and leaves its `with` blocks.

## Restart

```python
endpoint.restart()               # clients reconnect, counters stay
endpoint.restart(reset=True)     # a fresh history as well
```

\ref elk::core::Endpoint::restart "restart()" closes the endpoint and opens it again with the options it was created with: the clients are dropped and the same port listens again. A stopped endpoint is revived, but a thread that `stop()` joined is not started again, so call `start()` after it. The faults, hooks and devices stay, and so do the `/metrics` counters and the state history unless `reset` is true. A running thread keeps stepping; it holds the context lock between steps, so the restart waits for the step in progress. If the port cannot be opened again it raises `ElkError` and the endpoint stays closed, in the state `STOPPED`. See [the C library](../library/library-lifetimes.md#restarting-an-endpoint).

## Lifetimes

- The C memory of a context lives until `Context.close()`. The Python objects (`Device`, `Endpoint`) are handles that raise `ElkError` once their context is closed. `Context.remove_device()` is the one earlier release: it removes a device that no open endpoint serves, and its `Device` handle raises `ElkError` afterwards.
- The package keeps the hooks, sinks and function callbacks we install alive for as long as they are set, so we do not need to hold a reference ourselves. A hook is not part of a config, and goes away with its device or endpoint.
- A fallible call raises \ref elk::core::ElkError "ElkError", carrying the status code and the message of the C library (`elk_last_error`).

## Where next

You now know when a station starts, stops and who owns what. The C chapter has the same rules, the tutorial step ships the station, and the metrics reference lists what the control API reads.

- [Lifetimes and threading in C](../library/library-lifetimes.md)
- [Tutorial step 8: Stop it and ship it](../tutorial/tutorial-ship.md)
- [Metrics reference](../observability/metrics/metrics.md)
- \ref core.py "Python API reference"
