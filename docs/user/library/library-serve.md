# Serving from C and Python

In this chapter we pick a transport, create an endpoint, and step it from the program's own loop instead of handing the thread over. In Python we can also start it on a background thread, which is the shorter path.

An endpoint (addressed by its `id`, created below) exposes the devices of the context over one transport. It serves the devices the context has at the moment the endpoint is created. Devices added later are not served, so we build the devices first, as in [devices and points](library-device.md). A context holds up to `ELK_MAX_ENDPOINTS` endpoints (8), and the section on [several endpoints](#several-endpoints) shows how to share the devices between them.

We start with one endpoint: its options, a check, the call that creates it, and the loop that steps it.

## Options

An endpoint is described by an @ref elk_endpoint_t "elk_endpoint_t". We start from a zeroed struct, which matches the config defaults (TCP on `127.0.0.1:1502`, 8N1, no TLS), and change what we need. Port 0 is 1502; `any_port` asks the OS for a free port.

An endpoint is a link and a framing. The `link` (an @ref elk_link_options_t "elk_link_options_t") says how the bytes travel and holds the settings of that link only; the `framing` says how the frames look on it.

When the tutorial program runs with `--self-test`, it needs a private loopback TCP port. So it sets the address and a free port of the TCP link (a zeroed struct is Modbus TCP). `free_port()` is the program's own helper: it binds port 0 and reads back the port the OS chose.

```c
elk_endpoint_t options = { 0 };
...
options.link.kind = ELK_LINK_TCP; options.framing = ELK_FRAMING_MODBUS_MBAP;
options.link.tcp.address = "127.0.0.1";
options.link.tcp.port = free_port();
```

```python
options = elk.EndpointOptions(port=0, name="ep", http_address="127.0.0.1", http_port=0, http_control=True)
```

In Python \ref elk::core::EndpointOptions "EndpointOptions" holds the same settings as keyword fields, with the defaults of a config file (TCP on `127.0.0.1:1502`, loopback only). Port 0 makes the OS pick a free port, so tests run in parallel and nobody can take the port between the choice and the bind; \ref elk::core::Endpoint::port "Endpoint.port" reads the port the endpoint got and \ref elk::core::Endpoint::http_port "Endpoint.http_port" the HTTP one.

The links are `ELK_LINK_TCP` (optionally with TLS), `ELK_LINK_UDP`, `ELK_LINK_PTY` (a pseudo-terminal the endpoint creates), `ELK_LINK_SERIAL` (a serial device) and `ELK_LINK_FD` (a byte-stream descriptor you own). The framings are `ELK_FRAMING_MODBUS_MBAP` (on TCP and UDP only), `ELK_FRAMING_MODBUS_RTU` and `ELK_FRAMING_MODBUS_ASCII` (on any link); `ELK_FRAMING_MQTT` (on TCP only) makes an endpoint an [MQTT broker](library-mqtt-serve.md) for the MQTT points of its devices, and is also what a client or a remote speaks. A link and a framing that do not go together are refused with `ELK_ERR_INVALID` and a message that names both: an MBAP serial line, MQTT on UDP.

The `link` is a tagged union: `link.kind` selects the member that is read, `link.tcp`, `link.udp`, `link.serial` (also for a PTY) or `link.fd`. A zeroed struct is TCP. A client or a remote has the same `link` and `framing`, and no PTY or fd link. @ref ELK_LINKS "ELK_LINKS" and @ref ELK_FRAMINGS "ELK_FRAMINGS" list them with the name the config and the metrics use, to make a name table the way @ref ELK_RESULTS "ELK_RESULTS" does for the result codes; @ref elk_link_name "elk_link_name()" and @ref elk_framing_name "elk_framing_name()" give one.

A few rules apply to the options:

- Each link has its own settings struct (@ref elk_tcp_options_t "elk_tcp_options_t", `elk_udp_options_t`, `elk_serial_options_t`, `elk_fd_options_t`); the other links have none, so there is nothing to leave unset. The Modbus-only parts (`modbus`: the speed RTU timing uses on a TCP or UDP link, the frame gap, strict t1.5, character timing, broadcast) are on the endpoint. Strings we pass are copied.
- The serial link has `rs485`, an @ref elk_rs485_options_t "elk_rs485_options_t" (`mode`, `rts_active_low`, `rts_delay_before_us`, `rts_delay_after_us`, `set_rts`, `set_rts_user`). It controls the direction of an RS-485 bus, by the driver or by elk; see [RS-485](../transports/transport-rtu.md#rs-485) and [below](#rs-485-from-code). `elk_endpoint_check()` refuses `rs485.mode` on a PTY with `ELK_ERR_INVALID` (the other links have no `rs485` at all), and a driver without RS-485 support makes `elk_add_endpoint()` fail with `ELK_ERR_SERIAL`.
- We set `port` (or `http_port`) to 0 to let the OS pick a free port. @ref elk_get_endpoint_options "elk_get_endpoint_options()" of the created endpoint then reports the port it got, on every TCP and UDP link, with or without TLS. A restart fault reopens the endpoint on that port. A config still requires 1 to 65535.
- TCP and UDP listeners bind to loopback unless we set `address` to `0.0.0.0` on purpose.
- `address` (and `http_address`) is an IP address or a host name. A name is resolved with `getaddrinfo` when the endpoint is created or checked (`elk_endpoint_check`), IPv4 addresses first, and the first address that binds is used. A name that does not resolve fails with `ELK_ERR_INVALID` (`address 'NAME' is not an IP address and does not resolve to one`). Resolution blocks the calling thread for as long as the system resolver takes.

The `ELK_LINK_FD` link takes a byte-stream file descriptor we own (`link.fd.fd`), such as a socketpair or a PTY master. They make a test harness possible without any network: one end is the simulator, the other the client under test. The library never closes the descriptor.

### RS-485 from code

`rs485.mode` is one of three values:

- `ELK_RS485_OFF`.
- `ELK_RS485_KERNEL`: the driver toggles RTS.
- `ELK_RS485_RTS`: the endpoint toggles RTS itself. It asserts RTS, waits `rts_delay_before_us`, sends, waits until the last bit has left the UART, waits `rts_delay_after_us` and releases RTS. The delays are exact microseconds, and no new request is handled before the release.

With `ELK_RS485_RTS` we can set `rs485.set_rts`, an @ref elk_rts_fn "elk_rts_fn", to drive a GPIO or another direction pin instead of the RTS modem line:

```c
static void
set_direction(void* user, bool transmit)
{
	gpio_write(*(int*)user, transmit);
}

static int pin = 17;
elk_endpoint_t o = { 0 };

o.link.kind = ELK_LINK_SERIAL; o.framing = ELK_FRAMING_MODBUS_RTU;
o.link.serial.path                    = "/dev/ttyAMA0";
o.link.serial.baud                    = 19200;
o.link.serial.rs485.mode              = ELK_RS485_RTS;
o.link.serial.rs485.rts_delay_after_us = 300;
o.link.serial.rs485.set_rts           = set_direction;
o.link.serial.rs485.set_rts_user      = &pin;
```

```python
def direction(transmit: bool) -> None:
    gpio.write(17, transmit)   # True: enable the transmitter

opts = elk.EndpointOptions(link="serial", framing="rtu", path="/dev/ttyAMA0", baud=19200,
                            rs485=elk.Rs485Options("rts", rts_delay_after_us=300, set_rts=direction))
```

In Python the mode is `"off"`, `"kernel"` or `"rts"` of `Rs485Options`. The `Endpoint` (or `Client`, or the context for a remote) keeps the callback alive, and an exception it raises is printed.

The endpoint calls it with `false` when the line opens, and with `true` and `false` around every reply. The argument is the logical state (`true` enables the transmitter); `rts_active_low` is not applied to it.

The callback runs inside @ref elk_step "elk_step()" with the context lock held. It must return quickly, and it must not call elk functions on that context.

`set_rts` with another mode is `ELK_ERR_INVALID`. Without a callback the RTS modem line is used, and a port without one (a PTY) makes @ref elk_add_endpoint "elk_add_endpoint()" fail with `ELK_ERR_SERIAL`.

### From a config

If we loaded a config (see [devices and points](library-device.md#building-the-device-from-a-config-file)), @ref elk_load_config "elk_load_config()" describes it as options, its `(endpoint ...)` sections included, faults and all. We edit what we want to change in an endpoint and pass the options to @ref elk_build "elk_build()", which builds the devices and opens the endpoints; or we pass one endpoint to @ref elk_add_endpoint "elk_add_endpoint()" on a context we built with `check_only` set. The tutorial program starts from the file's options when there is one, and lets `--port` override the port.

In Python \ref elk::core::load_config "load_config()" reads a file and returns a `LoadedConfig`, a `BuildDesc` whose `endpoints` are the `(endpoint ...)` sections as `BuildEndpoint` (their `options` are `EndpointOptions`, their `faults` the endpoint faults); the list is empty when the file has none. \ref elk::core::Context::build "Context.build()" makes the context from it, endpoints included, and \ref elk::core::Context::serve "Context.serve()" serves one of them on a context that has none yet, faults included. \ref elk::core::Context::running_endpoints "Context.running_endpoints" lists the options of every running endpoint, and \ref elk::core::Context::endpoints "Context.endpoints" returns the `Endpoint` objects themselves, including ones that are created but not started. The example reads a profile, checks its endpoints with `check_only` and the same options in four transports (the keyword arguments of `check_endpoint` override fields of the options), then serves one of them under the profile's endpoint name and probes it:

```python
config = elk.load_config(str(ROOT / "profiles" / "flow-meter.scm"))
wanted = config.endpoints[0].options
print(f"the profile asks for {wanted.framing.name.lower()} on a {wanted.link.name.lower()} link, port {wanted.port}")
config.check_only = True      # check its endpoints, open none: the example opens its own below
with elk.Context.build(config) as ctx2:
    for other in (dict(), dict(link="udp"), dict(framing="rtu"), dict(framing="ascii")):
        ctx2.check_endpoint(wanted, port=0, **other)
    rtu = elk.EndpointOptions(framing="rtu", port=0, name=wanted.name)
    with ctx2.serve(rtu).start() as rtu_endpoint:
        rtu.port = rtu_endpoint.port
        print("rtu-tcp endpoint probe:", elk.probe(rtu, 1, 1000))
    print("RTU timing at 19200 baud:", elk.rtu_timing(19200))
```

```text
the profile asks for tcp on port 1502
rtu-tcp endpoint probe: True
RTU timing at 19200 baud: RtuTiming(t35_us=2006, gap_ms=3)
```

\ref elk::core::rtu_timing "rtu_timing()" tells the t3.5 and inter-frame gap a serial endpoint would use at a baud rate. An endpoint for a PTY (`transport="rtu-pty"`) exposes `Endpoint.pty_name` for a serial client to open.

## Check, then create

@ref elk_endpoint_check "elk_endpoint_check()" validates options exactly like create does, without opening anything. It checks the device path, the fd, the serial line, string lengths and the TLS files (through a throwaway TLS context). So a port that is in use still passes.

@ref elk_add_endpoint "elk_add_endpoint()" then starts the transport. The endpoint is addressed by `options.name`, a name that is required and unique in the context. In `main()`, `ctx` is the context and `g_ctx` is a global that [stopping](library-lifetimes.md#stopping-on-signals) explains: it lets Ctrl-C stop the endpoint.

```c
if (elk_endpoint_check(ctx, &options) != ELK_OK) { ... }
if (elk_add_endpoint(ctx, &options) != ELK_OK)
{
	fprintf(stderr, "endpoint: %s\n", elk_last_error(ctx));
	goto done;
}
endpoint = options.name;
elk_stop_on_signals(&g_ctx);
g_ctx = ctx;
```

```python
dev.add_endpoint("ep")                      # before the endpoint is created
ctx.check_endpoint(options)                 # validates the options without starting anything
endpoint = ctx.serve(options).start()       # creates the endpoint and runs it on a background thread
options.port, options.http_port = endpoint.port, endpoint.http_port
print("alive:", elk.probe(options, 1, 1000))
```

```text
alive: True
```

In Python \ref elk::core::Context::check_endpoint "Context.check_endpoint()" checks, \ref elk::core::Context::serve "Context.serve()" creates the endpoint and \ref elk::core::Endpoint::start "Endpoint.start()" runs it on a background thread, so the program keeps control of the process and there is no loop to write (the next section is for programs that want one; the asyncio package uses it, see [Python asyncio](../python/python-asyncio.md)). \ref elk::core::probe "probe()" is the client side of `elk --health`, described [below](#check-that-it-answers): it is how a test waits for an endpoint to be ready.

On failure, @ref elk_add_endpoint "elk_add_endpoint()" returns an @ref elk_result_t "elk_result_t" that tells why, and @ref elk_last_error "elk_last_error(ctx)" has the text. `elk_endpoint_check()` returns the same codes:

- `ELK_ERR_INVALID`: bad options, no devices, a limit.
- `ELK_ERR_SERIAL`: serial device or PTY.
- `ELK_ERR_LISTEN`: port in use or TLS setup.

The `elk` binary maps serial to exit status 1 and listen to 2. A TLS endpoint needs a library built with TLS; without it, creation fails with an error.

## The loop

Now we own the thread. @ref elk_step "elk_step()" runs one poll iteration (accept, read, answer, write whatever is ready) and returns after at most `max_wait_ms`: 0 means do not block, and -1 means wait until the nearest deadline. We interleave it with our own work.

In the tutorial program, `now_s()` is the program's clock in seconds, `st` is its `struct station`, `speed` is the `--speed` factor and `simulate()` is the process model of [host writes](library-simulate.md). Each pass of the loop advances the simulation by the real time elapsed since the last pass:

```c
while (elk_step(ctx, 100) == ELK_OK)
{
	double t = now_s();

	simulate(&st, (t - last) * speed);   /* host writes */
	last = t;
	...
}
```

The step returns an @ref elk_result_t "elk_result_t":

- `ELK_OK`: keep stepping;
- `ELK_STOPPED`: every endpoint stopped, or its byte-stream peer went away;
- `ELK_ERR_IO`: poll failed.

The wait doubles as our loop's timer. 100 ms here means the simulation advances at least ten times a second, even with no clients. If we have nothing else to do, @ref elk_run "elk_run()" steps until stopped for us.

Requests are answered inside `elk_step`. So the simulation, a hook or point callback and a host write never run concurrently with a request. A context has one lock, held while a request is answered and released while the step waits (see [threading](library-lifetimes.md#threading)). A host that wants a background thread can run `elk_run()` on it and keep calling `elk_device_*` from the others. A long computation between steps of our own loop still delays every client.

## Driving the context from your own event loop

`elk_step(ctx, 100)` blocks inside the library. That does not suit a host that already has an event loop (asyncio, libuv, GLib, a GUI). So we let the loop do the waiting instead. @ref elk_poll_fds "elk_poll_fds()" lists what the context is waiting for now and for how long. The host calls `elk_step(ctx, 0)` once something is ready or the time is up:

```c
elk_poll_fd_t fds[64];
size_t n;
int timeout_ms;

for (;;)
{
	elk_poll_fds(ctx, fds, 64, &n, &timeout_ms);
	/* register fds[i].fd for readability (ELK_POLL_IN) or writability (ELK_POLL_OUT)
	 * with your loop, wait for one of them or timeout_ms, then unregister them */
	if (elk_step(ctx, 0) != ELK_OK)
		break;
}
```

The descriptors are the listeners, the client connections, the datagram socket or serial descriptor, and those of the HTTP endpoint, for every transport. The set changes with the connections, so we ask again before every wait.

Some details of the call:

- `fd` is a file descriptor on POSIX and a `SOCKET` on Windows, carried as 64 bits.
- `timeout_ms` (at most 1000) is the next deadline of the endpoint: idle timeouts, delayed responses, frame timing. It is 0 when the endpoint was stopped, so the next step returns `ELK_STOPPED`.
- A Windows COM port cannot be watched by a host loop. On Windows it is left out of the list, and `timeout_ms` is capped to 1 ms while the endpoint has one open. The loop then steps every millisecond, and the step reads the port.
- The call does no I/O and takes the context lock like the other calls. An array that is too small gives `ELK_ERR_INVALID` with `*count` set to the size needed (64 always fit one endpoint).

@ref elk_poll_fds "elk_poll_fds()" does the same for every endpoint of the context, and `elk_step(ctx, 0)` follows it. It also honours the deadline of the register view. While the context has devices, its timeout is at most 10 ms, idle endpoints or not. A host loop therefore ticks them (ramps, `on-tick` handlers, machine timers) as often as @ref elk_run "elk_run()" does.

@ref elk_stop_endpoint "elk_stop_endpoint()" from another thread only sets a flag. Our loop has to wake itself after it, with a self-pipe or the loop's thread-safe call. Otherwise the stop is noticed at the next deadline, within one second. The Python package uses this for [`Endpoint.serve()`](../python/python-asyncio.md).

## Check that it answers

@ref elk_modbus_probe "elk_modbus_probe()" is what `elk --health` uses. It sends one FC 08 Return Query Data request to a unit of an endpoint. The result is one of these:

- `ELK_OK` for the echo, or for a Modbus exception;
- `ELK_ERR_IO`: no connection, or send or receive failed;
- `ELK_ERR_TIMEOUT`: no reply in time;
- `ELK_ERR_FRAME`: a malformed or unexpected reply.

The message is in `elk_last_error(NULL)`. A probe blocks with a deadline, so the thread that steps the endpoint cannot call it. The program's helper `probe_self()` therefore forks a child that probes, while the parent keeps stepping the endpoint until the child exits (`options` and `unit` are the endpoint options and unit id from above):

```c
pid_t pid = fork();
if (pid == 0)
	_exit(elk_modbus_probe(options, unit, 2000) == ELK_OK ? 0 : 1);
for (...)
{
	if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
	elk_step(ctx, 5);
}
```

In a real program, a probe thread or an external `elk --health` does the same.

The probe works for the TCP, UDP, RTU-over-TCP/UDP and ASCII-over-TCP/UDP modes. A wildcard bind is reached through loopback, and a TLS endpoint is only connected to. Serial and fd modes are rejected. A fault that drops or delays replies on the probed unit fails the probe.

With `--self-test` the program prints:

```text
  ok   elk_modbus_probe answers from a child process
```

## Several endpoints

To put devices on endpoints, we give each endpoint an `id` in its options, and then assign devices with @ref elk_device_add_endpoint "elk_device_add_endpoint()". We do this before creating the endpoints. Calling it again puts a device on several endpoints.

Three things help to inspect and undo assignments:

- @ref elk_device_remove_endpoint "elk_device_remove_endpoint()" drops an assignment. It cannot drop one while an open endpoint serves the device, so we remove the endpoint first.
- @ref elk_list "elk_list()" with `ELK_OBJECT_ENDPOINT` and a device name lists the assignments of that device.
- @ref elk_list "elk_list()" with `ELK_OBJECT_DEVICE` and an endpoint name lists the devices the endpoint was created with. An endpoint keeps them.

In Python the assignments are \ref elk::core::Device::add_endpoint "Device.add_endpoint()", \ref elk::core::Device::remove_endpoint "Device.remove_endpoint()" (refused while an open endpoint serves the device), \ref elk::core::Device::endpoints "Device.endpoints" and \ref elk::core::Endpoint::devices "Endpoint.devices".

An endpoint serves only the devices that list its id. A device that lists none is served by no endpoint and is only simulated. Unit ids must be unique per endpoint, so two devices of the context may share one when they are on different endpoints.

All endpoints of the context live in the context's arena (see [lifetimes](library-lifetimes.md)). Two calls drive them together:

- @ref elk_step "elk_step()" runs one frame: it ticks every device of the context and polls all the endpoints.
- @ref elk_run "elk_run()" runs frames of at most 10 ms until stopped, with or without an endpoint.

@ref elk_stop "elk_stop()" stops them all, and also ends a device-only simulation. It ends that run, not the context: the step that reports the stop uses it up. A later `elk_step()` or `elk_run()` simulates the devices again and serves endpoints created since (we close the stopped ones first).

A file with several `(endpoint ...)` forms gives several entries: `endpoint_count` of the @ref elk_options_t "elk_options_t" that @ref elk_load_config "elk_load_config()" fills says how many, and `elk_build()` opens each `endpoints[i]` (or we pass them to `elk_add_endpoint()` ourselves).

@ref elk_list "elk_list()" with `ELK_OBJECT_ENDPOINT` and no scope lists the running endpoints of a context in creation order. @ref elk_get_endpoint_options "elk_get_endpoint_options()" returns the options an endpoint was created with, so a host can show what runs even when other code created it.

## An HTTP endpoint and the web UI

The options also carry the observability endpoint. With `--http PORT`, the tutorial program sets three fields before creating the endpoint (`http_port` is the number from the command line):

```c
options.http_address = "127.0.0.1";
options.http_port = http_port;
options.http_ui = true;
```

These fields mean:

- `http_address` (NULL = off) serves `/healthz`, `/readyz` and `/metrics`.
- `http_control` adds the unauthenticated `/api/` [runtime control API](../observability/api/control-api.md).
- `http_ui` serves the [web UI](../observability/web-ui.md) on `/`, and implies the control API.
- `http_allowed_hosts` lists extra Host names those two accept.

The HTTP endpoint is part of the same step loop. We keep it on loopback, since the control API has no authentication.

## Showing the register values

@ref elk_set_tui "elk_set_tui()" (10 to 60000; 0 = off) shows the points of all the devices of the context while it is stepped. It draws a table in place when stdout is a terminal, and text or JSON lines otherwise (a full snapshot, then changes). It is the same view as `elk --tui`. See [tui](../config/tui.md).

It is a setting of the context, not of an endpoint, so it also works with no endpoint. @ref elk_step "elk_step()" and @ref elk_run "elk_run()" draw it, and the log lines go below the table while it is on. A host log sink installed with @ref elk_set_log_sink "elk_set_log_sink()" keeps them.

## Where next

The endpoint now serves the device from your loop (or from its thread). [Host writes](library-simulate.md) shows how the program moves values while clients read them, and [hooks](library-hooks.md) shows how it reacts to what they send.

- [Tutorial step 2: Choose a protocol and serve it](../tutorial/tutorial-serve.md) serves the station over Modbus and MQTT.
- [Health, readiness and metrics endpoint](../observability/http-endpoint.md) describes the HTTP endpoint the example turned on.
- \ref core.py "Python API reference"
