# Serving from C

Pick a transport, create the server, and step it from the program's own loop instead of handing the thread over.

A server (`mogbus_server_t*`, created below) exposes the devices of the context at the moment it is created, over one transport. Devices added later are not served, so build the devices first, as in [devices and points](library-device.md). A context holds up to `MOGBUS_MAX_SERVERS` servers.

## Several servers

Give each server an `id` in its options and assign devices with @ref mogbus_device_add_server "mogbus_device_add_server()" (call it again to put a device on several servers) before creating the servers. A server with an id serves the devices that list it; a server without one serves the devices that list none, which is every device unless some were assigned. Unit ids must be unique per server, so two devices of the context may share one when they are on different servers. All servers of the context live in the context's arena (see [lifetimes](library-lifetimes.md)) and are driven together by @ref mogbus_step "mogbus_step()" (one poll for all of them) or @ref mogbus_run "mogbus_run()"; @ref mogbus_stop "mogbus_stop()" stops them all. After @ref mogbus_load_config "mogbus_load_config()" of a file with several `(server ...)` forms, @ref mogbus_config_server_count "mogbus_config_server_count()" says how many there are and @ref mogbus_server_create_from_config_at "mogbus_server_create_from_config_at()" creates each one. `mogbus_server_create_from_config()` creates the first. @ref mogbus_server_at "mogbus_server_at()" lists the running servers of a context in creation order and @ref mogbus_server_options "mogbus_server_options()" returns the options a server was created with, so a host can show what runs even when other code created it.

## Options

A server is described by a @ref mogbus_server_options_t "mogbus_server_options_t". Start from @ref mogbus_server_options_defaults "mogbus_server_options_defaults()", which matches the config defaults (TCP on `127.0.0.1:1502`, 8N1, no TLS), and change what you need. When the tutorial program runs with `--self-test` it needs a private loopback TCP port, so it sets the mode, the bind address and a free port (`free_port()` is the program's own helper: it binds port 0 and reads back the port the OS chose):

```c
mogbus_server_options_t options = mogbus_server_options_defaults();
...
options.mode = MOGBUS_MODE_TCP;
options.bind_address = "127.0.0.1";
options.port = free_port();
```

Every transport of the `mogbus` binary is a `mogbus_mode_t`: Modbus TCP (optionally TLS), RTU, ASCII, RTU-over-TCP, ASCII-over-TCP, and the UDP modes, plus PTY, serial-device and file-descriptor variants of RTU and ASCII. Clients and remotes use the same enum (the network modes, plus `MOGBUS_MODE_RTU_DEVICE` / `MOGBUS_MODE_ASCII_DEVICE` for a serial line), and @ref mogbus_mode_name "mogbus_mode_name()" gives the name a config uses for it, such as `rtu-tcp`. The serial device modes also read `rs485` (a @ref mogbus_rs485_options_t "mogbus_rs485_options_t": `mode`, `rts_active_low`, `rts_delay_before_us`, `rts_delay_after_us`, `set_rts`, `set_rts_user`; RS-485 direction control by the driver or by mogbus, see [RS-485](../transports/transport-rtu.md#rs-485) and [below](#rs-485-from-code)): `mogbus_server_check()` refuses `rs485.mode` in any other mode with `MOGBUS_ERR_INVALID`, and a driver without RS-485 support makes `mogbus_server_create()` fail with `MOGBUS_ERR_SERIAL`. Which fields a mode reads is listed on @ref mogbus_server_options_t "the options struct"; fields a mode does not use are ignored. Strings you pass are copied. TCP-family and UDP listeners bind to loopback unless you set `bind_address` to `0.0.0.0` on purpose. `bind_address` (and `http_bind_address`) is an IP address or a host name: a name is resolved with `getaddrinfo` when the server is created or checked (`mogbus_server_check`), IPv4 addresses first, and the first address that binds is used; a name that does not resolve fails with `MOGBUS_ERR_INVALID` (`bind address 'NAME' is not an IP address and does not resolve to one`). Resolution blocks the calling thread for as long as the system resolver takes.

The `*_FD` modes take a byte-stream file descriptor you own (a socketpair or a PTY master), which makes a test harness possible without any network: one end is the simulator, the other the client under test. The library never closes it.

### RS-485 from code

`rs485.mode` is `MOGBUS_RS485_OFF`, `MOGBUS_RS485_KERNEL` (the driver toggles RTS) or `MOGBUS_RS485_RTS` (the server toggles RTS itself: assert, wait `rts_delay_before_us`, send, wait until the last bit has left the UART, wait `rts_delay_after_us`, release; the delays are exact microseconds and no new request is handled before the release). With `MOGBUS_RS485_RTS` you can set `rs485.set_rts`, a @ref mogbus_rts_fn "mogbus_rts_fn", to drive a GPIO or another direction pin instead of the RTS modem line:

```c
static void
set_direction(void* user, bool transmit)
{
	gpio_write(*(int*)user, transmit);
}

static int pin = 17;
mogbus_server_options_t o = mogbus_server_options_defaults();

o.mode                    = MOGBUS_MODE_RTU_DEVICE;
o.path                    = "/dev/ttyAMA0";
o.baud                    = 19200;
o.rs485.mode              = MOGBUS_RS485_RTS;
o.rs485.rts_delay_after_us = 300;
o.rs485.set_rts           = set_direction;
o.rs485.set_rts_user      = &pin;
```

The server calls it with `false` when the line opens and with `true` and `false` around every reply. The argument is the logical state (`true` enables the transmitter); `rts_active_low` is not applied to it. The callback runs inside @ref mogbus_server_step "mogbus_server_step()" with the context lock held, so it must return quickly and must not call mogbus functions on that context. `set_rts` with another mode is `MOGBUS_ERR_INVALID`. Without a callback the RTS modem line is used, and a port without one (a PTY) makes @ref mogbus_server_create "mogbus_server_create()" fail with `MOGBUS_ERR_SERIAL`.

If you loaded a config (see [devices and points](library-device.md#building-the-device-from-a-config-file)), @ref mogbus_config_server_options "mogbus_config_server_options()" gives you its `(server ...)` section as options, and @ref mogbus_server_create_from_config "mogbus_server_create_from_config()" creates the server from it directly. The tutorial program starts from the file's options when there is one, and lets `--port` override the port.

## Check, then create

@ref mogbus_server_check "mogbus_server_check()" validates options exactly like create (device path, fd, serial line, string lengths, TLS files through a throwaway TLS context) without opening anything, so a port that is in use still passes. @ref mogbus_server_create "mogbus_server_create()" then starts the transport and hands the server back through its last parameter (NULL on failure). In `main()`, `ctx` is the context and `g_server` a global that [stopping](library-lifetimes.md#stopping-on-signals) explains (it lets Ctrl-C stop the server):

```c
if (mogbus_server_check(ctx, &options) != MOGBUS_OK) { ... }
if (mogbus_server_create(ctx, &options, &server) != MOGBUS_OK)
{
	fprintf(stderr, "server: %s\n", mogbus_last_error(ctx));
	goto done;
}
g_server = server;
```

On failure @ref mogbus_server_create "mogbus_server_create()" returns a @ref mogbus_result_t "mogbus_result_t" that tells why and @ref mogbus_last_error "mogbus_last_error(ctx)" has the text; `mogbus_server_check()` returns the same codes: `MOGBUS_ERR_INVALID` (bad options, no devices, a limit), `MOGBUS_ERR_SERIAL` (serial device or PTY) or `MOGBUS_ERR_LISTEN` (port in use or TLS setup). The `mogbus` binary maps serial to exit status 1 and listen to 2. A TLS server needs a library built with TLS; without it creation fails with an error.

## The loop

You own the thread. @ref mogbus_server_step "mogbus_server_step()" runs one poll iteration (accept, read, answer, write whatever is ready) and returns after at most `max_wait_ms` (0 = do not block, -1 = until the server's next deadline). Interleave it with your own work. In the tutorial program, `now_s()` is the program's clock in seconds, `st` the `struct station` of the tutorial program, `speed` the `--speed` factor and `simulate()` the process model of [host writes](library-simulate.md); each pass of the loop advances the simulation by the real time elapsed since the last pass:

```c
while (mogbus_server_step(server, 100) == MOGBUS_STEP_CONTINUE)
{
	double t = now_s();

	simulate(&st, (t - last) * speed);   /* host writes */
	last = t;
	...
}
```

It returns `MOGBUS_STEP_CONTINUE`, `MOGBUS_STEP_DONE` (stopped, or the byte-stream peer went away) or `MOGBUS_STEP_ERROR` (poll failed). The wait doubles as your loop's timer: 100 ms here means the simulation advances at least ten times a second even with no clients. If you have nothing else to do, @ref mogbus_server_run "mogbus_server_run()" steps until stopped for you.

Requests are answered inside `mogbus_server_step`, so the simulation, the access hook and a host write never run concurrently with a request: a context has one lock, held while a request is answered and released while the step waits (see [threading](library-lifetimes.md#threading)). A host that wants a background thread can run `mogbus_server_run()` on it and keep calling `mogbus_device_*` from the others. A long computation between steps of your own loop still delays every client.

## Driving the server from your own event loop

`mogbus_server_step(server, 100)` blocks inside the library, which does not suit a host that already has an event loop (asyncio, libuv, GLib, a GUI). Let the loop do the waiting instead. @ref mogbus_server_poll_fds "mogbus_server_poll_fds()" lists what the server is waiting for now and for how long, and the host calls `mogbus_server_step(server, 0)` once something is ready or the time is up:

```c
mogbus_poll_fd_t fds[64];
size_t n;
int timeout_ms;

for (;;)
{
	mogbus_server_poll_fds(server, fds, 64, &n, &timeout_ms);
	/* register fds[i].fd for readability (MOGBUS_POLL_IN) or writability (MOGBUS_POLL_OUT)
	 * with your loop, wait for one of them or timeout_ms, then unregister them */
	if (mogbus_server_step(server, 0) != MOGBUS_STEP_CONTINUE)
		break;
}
```

The descriptors are listeners, client connections, the datagram socket or serial descriptor and those of the HTTP endpoint, for every transport. The set changes with the connections, so ask again before every wait. `fd` is a file descriptor on POSIX and a `SOCKET` on Windows, carried as 64 bits. `timeout_ms` (at most 1000) is the next deadline of the server (idle timeouts, delayed responses, frame timing) and is 0 when the server was stopped, so the next step returns `MOGBUS_STEP_DONE`. A Windows COM port cannot be watched by a host loop, so on Windows it is left out of the list and `timeout_ms` is capped to 1 ms while the server has one open: the loop then steps every millisecond and the step reads the port. The call does no I/O and takes the context lock like the other calls; an array too small gives `MOGBUS_ERR_INVALID` with `*count` set to the size needed (64 always fit one server). @ref mogbus_poll_fds "mogbus_poll_fds()" does the same for every server of the context, to be followed by `mogbus_step(ctx, 0)`, and also honours the deadline of the register view. @ref mogbus_server_stop "mogbus_server_stop()" from another thread only sets a flag: have your loop wake itself (a self-pipe or the loop's thread-safe call) after it, or it is noticed at the next deadline, within one second. The Python package uses this for [`Server.serve()`](../python/python-asyncio.md).

## Check that it answers

@ref mogbus_probe "mogbus_probe()" is what `mogbus --health` uses: one FC 08 Return Query Data request to a unit of a server, `MOGBUS_OK` for the echo or a Modbus exception, otherwise `MOGBUS_ERR_IO` (no connection, send or receive failed), `MOGBUS_ERR_TIMEOUT` (no reply in time) or `MOGBUS_ERR_FRAME` (a malformed or unexpected reply), with the message in `mogbus_last_error(NULL)`. It blocks with a deadline, so the thread that steps the server cannot call it. The program's helper `probe_self()` therefore forks a child that probes while the parent keeps stepping the server until the child exits (`options` and `unit` are the server options and unit id from above):

```c
pid_t pid = fork();
if (pid == 0)
	_exit(mogbus_probe(options, unit, 2000) == MOGBUS_OK ? 0 : 1);
for (...)
{
	if (waitpid(pid, &status, WNOHANG) == pid) return WIFEXITED(status) && WEXITSTATUS(status) == 0;
	mogbus_server_step(server, 5);
}
```

In a real program a probe thread or an external `mogbus --health` does the same. It works for the TCP, UDP, RTU-over-TCP/UDP and ASCII-over-TCP/UDP modes (a wildcard bind is reached through loopback, a TLS server is only connected to) and rejects serial and fd modes. A fault that drops or delays replies on the probed unit fails it. With `--self-test` the program prints:

```text
  ok   mogbus_probe answers from a child process
```

## An HTTP endpoint and the web UI

The options also carry the observability endpoint. With `--http PORT` the tutorial program sets three fields before creating the server (`http_port` is the number from the command line):

```c
options.http_bind_address = "127.0.0.1";
options.http_port = http_port;
options.http_ui = true;
```

`http_bind_address` (NULL = off) serves `/healthz`, `/readyz` and `/metrics`; `http_control` adds the unauthenticated `/api/` [runtime control API](../observability/api/control-api.md); `http_ui` serves the [web UI](../observability/web-ui.md) on `/` and implies the control API. `http_allowed_hosts` lists extra Host names those two accept. The endpoint is part of the same step loop; keep it on loopback, since the control API has no authentication.

## Showing the register values

`show_registers_ms` (10 to 60000; 0 = off) asks the context to show the points of all its devices while it is stepped: a table redrawn in place when stdout is a terminal, text or JSON lines otherwise (full snapshot, then changes), the same view as `mogbus --show-registers`. It is drawn by @ref mogbus_step "mogbus_step()" and @ref mogbus_run "mogbus_run()", at the smallest interval any live server asked for, and the log lines go below the table while it is on (a host log sink installed with @ref mogbus_set_log_sink "mogbus_set_log_sink()" keeps them). See [show-registers](../config/server/show-registers.md).

