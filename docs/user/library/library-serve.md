# Serving from C

In this chapter we pick a transport, create an endpoint, and step it from the program's own loop instead of handing the thread over.

An endpoint (addressed by its `id`, created below) exposes the devices of the context over one transport. It serves the devices the context has at the moment the endpoint is created. Devices added later are not served, so we build the devices first, as in [devices and points](library-device.md). A context holds up to `ELK_MAX_ENDPOINTS` endpoints, and the section on [several endpoints](#several-endpoints) shows how to share the devices between them.

We start with one endpoint: its options, a check, the call that creates it, and the loop that steps it.

## Options

An endpoint is described by an @ref elk_endpoint_options_t "elk_endpoint_options_t". We start from a zeroed struct, which matches the config defaults (TCP on `127.0.0.1:1502`, 8N1, no TLS), and change what we need. Port 0 is 1502; `any_port` asks the OS for a free port.

When the tutorial program runs with `--self-test`, it needs a private loopback TCP port. So it sets the mode, the address and a free port. `free_port()` is the program's own helper: it binds port 0 and reads back the port the OS chose.

```c
elk_endpoint_options_t options = { 0 };
...
options.transport = ELK_TRANSPORT_TCP;
options.address = "127.0.0.1";
options.port = free_port();
```

Every transport of the `elk` binary is an `elk_transport_t`:

- Modbus TCP, optionally with TLS;
- RTU and ASCII, over a serial line;
- RTU-over-TCP and ASCII-over-TCP;
- the UDP transports;
- PTY, serial-device and file-descriptor variants of RTU and ASCII.

Clients and remotes use the same enum: the network transports, plus `ELK_TRANSPORT_RTU_DEVICE` and `ELK_TRANSPORT_ASCII_DEVICE` for a serial line. @ref elk_transport_name "elk_transport_name()" gives the name a config uses for a transport, such as `rtu-tcp`.

A few rules apply to the options:

- Which fields a transport reads is listed on @ref elk_endpoint_options_t "the options struct". Fields a transport does not use are ignored. Strings we pass are copied.
- The serial device transports also read `rs485`, an @ref elk_rs485_options_t "elk_rs485_options_t" (`mode`, `rts_active_low`, `rts_delay_before_us`, `rts_delay_after_us`, `set_rts`, `set_rts_user`). It controls the direction of an RS-485 bus, by the driver or by elk; see [RS-485](../transports/transport-rtu.md#rs-485) and [below](#rs-485-from-code). `elk_endpoint_check()` refuses `rs485.mode` in any other transport with `ELK_ERR_INVALID`, and a driver without RS-485 support makes `elk_endpoint_create()` fail with `ELK_ERR_SERIAL`.
- We set `port` (or `http_port`) to 0 to let the OS pick a free port. @ref elk_endpoint_options "elk_endpoint_options()" of the created endpoint then reports the port it got, in every TCP-family and UDP transport, with or without TLS. A restart fault reopens the endpoint on that port. A config still requires 1 to 65535.
- TCP-family and UDP listeners bind to loopback unless we set `address` to `0.0.0.0` on purpose.
- `address` (and `http_address`) is an IP address or a host name. A name is resolved with `getaddrinfo` when the endpoint is created or checked (`elk_endpoint_check`), IPv4 addresses first, and the first address that binds is used. A name that does not resolve fails with `ELK_ERR_INVALID` (`address 'NAME' is not an IP address and does not resolve to one`). Resolution blocks the calling thread for as long as the system resolver takes.

The `*_FD` modes take a byte-stream file descriptor we own, such as a socketpair or a PTY master. They make a test harness possible without any network: one end is the simulator, the other the client under test. The library never closes the descriptor.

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
elk_endpoint_options_t o = { 0 };

o.transport               = ELK_TRANSPORT_RTU_DEVICE;
o.path                    = "/dev/ttyAMA0";
o.baud                    = 19200;
o.rs485.mode              = ELK_RS485_RTS;
o.rs485.rts_delay_after_us = 300;
o.rs485.set_rts           = set_direction;
o.rs485.set_rts_user      = &pin;
```

The endpoint calls it with `false` when the line opens, and with `true` and `false` around every reply. The argument is the logical state (`true` enables the transmitter); `rts_active_low` is not applied to it.

The callback runs inside @ref elk_endpoint_step "elk_endpoint_step()" with the context lock held. It must return quickly, and it must not call elk functions on that context.

`set_rts` with another mode is `ELK_ERR_INVALID`. Without a callback the RTS modem line is used, and a port without one (a PTY) makes @ref elk_endpoint_create "elk_endpoint_create()" fail with `ELK_ERR_SERIAL`.

### From a config

If we loaded a config (see [devices and points](library-device.md#building-the-device-from-a-config-file)), @ref elk_config_endpoint_options "elk_config_endpoint_options()" gives us its `(endpoint ...)` section as options. @ref elk_endpoint_create_from_config "elk_endpoint_create_from_config()" creates the endpoint from it directly. The tutorial program starts from the file's options when there is one, and lets `--port` override the port.

## Check, then create

@ref elk_endpoint_check "elk_endpoint_check()" validates options exactly like create does, without opening anything. It checks the device path, the fd, the serial line, string lengths and the TLS files (through a throwaway TLS context). So a port that is in use still passes.

@ref elk_endpoint_create "elk_endpoint_create()" then starts the transport. The endpoint is addressed by `options.id`, a name that is required and unique in the context. In `main()`, `ctx` is the context and `g_ctx` is a global that [stopping](library-lifetimes.md#stopping-on-signals) explains: it lets Ctrl-C stop the endpoint.

```c
if (elk_endpoint_check(ctx, &options) != ELK_OK) { ... }
if (elk_endpoint_create(ctx, &options) != ELK_OK)
{
	fprintf(stderr, "endpoint: %s\n", elk_last_error(ctx));
	goto done;
}
endpoint = options.id;
elk_stop_on_signals(&g_ctx, endpoint);
g_ctx = ctx;
```

On failure, @ref elk_endpoint_create "elk_endpoint_create()" returns an @ref elk_result_t "elk_result_t" that tells why, and @ref elk_last_error "elk_last_error(ctx)" has the text. `elk_endpoint_check()` returns the same codes:

- `ELK_ERR_INVALID`: bad options, no devices, a limit.
- `ELK_ERR_SERIAL`: serial device or PTY.
- `ELK_ERR_LISTEN`: port in use or TLS setup.

The `elk` binary maps serial to exit status 1 and listen to 2. A TLS endpoint needs a library built with TLS; without it, creation fails with an error.

## The loop

Now we own the thread. @ref elk_endpoint_step "elk_endpoint_step()" runs one poll iteration (accept, read, answer, write whatever is ready) and returns after at most `max_wait_ms`: 0 means do not block, and -1 means wait until the endpoint's next deadline. We interleave it with our own work.

In the tutorial program, `now_s()` is the program's clock in seconds, `st` is its `struct station`, `speed` is the `--speed` factor and `simulate()` is the process model of [host writes](library-simulate.md). Each pass of the loop advances the simulation by the real time elapsed since the last pass:

```c
while (elk_endpoint_step(ctx, endpoint, 100) == ELK_STEP_CONTINUE)
{
	double t = now_s();

	simulate(&st, (t - last) * speed);   /* host writes */
	last = t;
	...
}
```

The step returns one of three values:

- `ELK_STEP_CONTINUE`;
- `ELK_STEP_DONE`: stopped, or the byte-stream peer went away;
- `ELK_STEP_ERROR`: poll failed.

The wait doubles as our loop's timer. 100 ms here means the simulation advances at least ten times a second, even with no clients. If we have nothing else to do, @ref elk_endpoint_run "elk_endpoint_run()" steps until stopped for us.

Requests are answered inside `elk_endpoint_step`. So the simulation, a hook or point callback and a host write never run concurrently with a request. A context has one lock, held while a request is answered and released while the step waits (see [threading](library-lifetimes.md#threading)). A host that wants a background thread can run `elk_endpoint_run()` on it and keep calling `elk_device_*` from the others. A long computation between steps of our own loop still delays every client.

## Driving the endpoint from your own event loop

`elk_endpoint_step(ctx, endpoint, 100)` blocks inside the library. That does not suit a host that already has an event loop (asyncio, libuv, GLib, a GUI). So we let the loop do the waiting instead. @ref elk_endpoint_poll_fds "elk_endpoint_poll_fds()" lists what the endpoint is waiting for now and for how long. The host calls `elk_endpoint_step(ctx, endpoint, 0)` once something is ready or the time is up:

```c
elk_poll_fd_t fds[64];
size_t n;
int timeout_ms;

for (;;)
{
	elk_endpoint_poll_fds(ctx, endpoint, fds, 64, &n, &timeout_ms);
	/* register fds[i].fd for readability (ELK_POLL_IN) or writability (ELK_POLL_OUT)
	 * with your loop, wait for one of them or timeout_ms, then unregister them */
	if (elk_endpoint_step(ctx, endpoint, 0) != ELK_STEP_CONTINUE)
		break;
}
```

The descriptors are the listeners, the client connections, the datagram socket or serial descriptor, and those of the HTTP endpoint, for every transport. The set changes with the connections, so we ask again before every wait.

Some details of the call:

- `fd` is a file descriptor on POSIX and a `SOCKET` on Windows, carried as 64 bits.
- `timeout_ms` (at most 1000) is the next deadline of the endpoint: idle timeouts, delayed responses, frame timing. It is 0 when the endpoint was stopped, so the next step returns `ELK_STEP_DONE`.
- A Windows COM port cannot be watched by a host loop. On Windows it is left out of the list, and `timeout_ms` is capped to 1 ms while the endpoint has one open. The loop then steps every millisecond, and the step reads the port.
- The call does no I/O and takes the context lock like the other calls. An array that is too small gives `ELK_ERR_INVALID` with `*count` set to the size needed (64 always fit one endpoint).

@ref elk_poll_fds "elk_poll_fds()" does the same for every endpoint of the context, and `elk_step(ctx, 0)` follows it. It also honours the deadline of the register view. While the context has devices, its timeout is at most 10 ms, idle endpoints or not. A host loop therefore ticks them (ramps, `on-tick` handlers, machine timers) as often as @ref elk_run "elk_run()" does.

@ref elk_endpoint_stop "elk_endpoint_stop()" from another thread only sets a flag. Our loop has to wake itself after it, with a self-pipe or the loop's thread-safe call. Otherwise the stop is noticed at the next deadline, within one second. The Python package uses this for [`Endpoint.serve()`](../python/python-asyncio.md).

## Check that it answers

@ref elk_probe "elk_probe()" is what `elk --health` uses. It sends one FC 08 Return Query Data request to a unit of an endpoint. The result is one of these:

- `ELK_OK` for the echo, or for a Modbus exception;
- `ELK_ERR_IO`: no connection, or send or receive failed;
- `ELK_ERR_TIMEOUT`: no reply in time;
- `ELK_ERR_FRAME`: a malformed or unexpected reply.

The message is in `elk_last_error(NULL)`. A probe blocks with a deadline, so the thread that steps the endpoint cannot call it. The program's helper `probe_self()` therefore forks a child that probes, while the parent keeps stepping the endpoint until the child exits (`options` and `unit` are the endpoint options and unit id from above):

```c
pid_t pid = fork();
if (pid == 0)
	_exit(elk_probe(options, unit, 2000) == ELK_OK ? 0 : 1);
for (...)
{
	if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
	elk_endpoint_step(ctx, endpoint, 5);
}
```

In a real program, a probe thread or an external `elk --health` does the same.

The probe works for the TCP, UDP, RTU-over-TCP/UDP and ASCII-over-TCP/UDP modes. A wildcard bind is reached through loopback, and a TLS endpoint is only connected to. Serial and fd modes are rejected. A fault that drops or delays replies on the probed unit fails the probe.

With `--self-test` the program prints:

```text
  ok   elk_probe answers from a child process
```

## Several endpoints

To put devices on endpoints, we give each endpoint an `id` in its options, and then assign devices with @ref elk_device_add_endpoint "elk_device_add_endpoint()". We do this before creating the endpoints. Calling it again puts a device on several endpoints.

Three things help to inspect and undo assignments:

- @ref elk_device_remove_endpoint "elk_device_remove_endpoint()" drops an assignment. It cannot drop one while an open endpoint serves the device, so we remove the endpoint first.
- @ref elk_list "elk_list()" with `ELK_OBJECT_ENDPOINT` and a device name lists the assignments of that device.
- @ref elk_list "elk_list()" with `ELK_OBJECT_DEVICE` and an endpoint id lists the devices the endpoint was created with. An endpoint keeps them.

An endpoint serves only the devices that list its id. A device that lists none is served by no endpoint and is only simulated. Unit ids must be unique per endpoint, so two devices of the context may share one when they are on different endpoints.

All endpoints of the context live in the context's arena (see [lifetimes](library-lifetimes.md)). Two calls drive them together:

- @ref elk_step "elk_step()" runs one frame: it ticks every device of the context and polls all the endpoints.
- @ref elk_run "elk_run()" runs frames of at most 10 ms until stopped, with or without an endpoint.

@ref elk_stop "elk_stop()" stops them all, and also ends a device-only simulation. It ends that run, not the context: the step that reports the stop uses it up. A later `elk_step()` or `elk_run()` simulates the devices again and serves endpoints created since (we close the stopped ones first).

After @ref elk_load_config "elk_load_config()" of a file with several `(endpoint ...)` forms, @ref elk_config_endpoint_count "elk_config_endpoint_count()" says how many there are, and @ref elk_endpoint_create_from_config_at "elk_endpoint_create_from_config_at()" creates each one. `elk_endpoint_create_from_config()` creates the first.

@ref elk_list "elk_list()" with `ELK_OBJECT_ENDPOINT` and no scope lists the running endpoints of a context in creation order. @ref elk_endpoint_options "elk_endpoint_options()" returns the options an endpoint was created with, so a host can show what runs even when other code created it.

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

The endpoint now serves the device from your loop. [Host writes](library-simulate.md) shows how the program moves values while clients read them, and [hooks](library-hooks.md) shows how it reacts to what they send.
