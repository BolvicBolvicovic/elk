# Devices and points in C

Create a context, add the pumping-station device to it and describe its points, strings, ramps, a clock field, an event log and a FIFO, either in code or from a config file.

## Context and device

Everything the library allocates belongs to a context, created with @ref mogbus_create "mogbus_create()" and released with @ref mogbus_destroy "mogbus_destroy()". A context holds up to `MOGBUS_MAX_DEVICES` devices; each device has one unit id, the address a client puts in its requests. Memory comes from an arena owned by the context, so there is no per-device free and no `malloc` in the library.

`main()` creates the context, and `build_device()` adds the device to it and stores the handle in `st->dev` (`unit` is 1 unless `--unit` says otherwise):

```c
mogbus_t* ctx = NULL;
mogbus_create(&ctx);                /* in main() */
...
error = mogbus_add_device(ctx, unit, "Pump station", &st->dev);
```

Every fallible call returns a @ref mogbus_result_t "mogbus_result_t": `MOGBUS_OK` or the reason. A call that makes an object (@ref mogbus_create "mogbus_create()", @ref mogbus_add_device "mogbus_add_device()", @ref mogbus_server_create "mogbus_server_create()", @ref mogbus_client_open "mogbus_client_open()") hands it back through its last parameter, which is set to NULL on failure. @ref mogbus_add_device "mogbus_add_device()" fails on a name that is too long or when the context has 16 devices. The text of the failure is kept by the context: @ref mogbus_last_error "mogbus_last_error(ctx)". That is why `build_device()` simply returns what `mogbus_add_device()` returned.

## Points

A point is a @ref mogbus_point_t "mogbus_point_t": zero-initialise it and set what you need. A zeroed point is a static 0 of type u16 in the coil table, so bit points need `type = MOGBUS_TYPE_BOOL`. `build_device()` lists the station's points in an array of designated initializers and adds them in a loop with @ref mogbus_device_add_point "mogbus_device_add_point()". These four entries are the setpoint (a float32 starting at 2.5), the mode (a u16 starting at auto), the run command (a coil) and the run seconds (a u32):

```c
{ .space = MOGBUS_HOLDING, .address = HOLD_SETPOINT, .type = MOGBUS_TYPE_F32, .value = 2.5 },
{ .space = MOGBUS_HOLDING, .address = HOLD_MODE, .type = MOGBUS_TYPE_U16, .value = MODE_AUTO },
{ .space = MOGBUS_COIL, .address = COIL_RUN, .type = MOGBUS_TYPE_BOOL },
{ .space = MOGBUS_INPUT, .address = IN_RUN_SECONDS, .type = MOGBUS_TYPE_U32 },
```

`MODE_AUTO` is the program's own constant for mode 1. The loop that adds the whole array stops at the first failure:

```c
for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++)
{
	error = mogbus_device_add_point(st->dev, &points[i]);
	if (error != MOGBUS_OK)
		return error;
}
```

A float32 or u32 occupies two registers, so setpoint (holding 0-1) and mode (holding 2) sit side by side without overlapping; the library rejects overlaps and addresses above 65535. The types are `U16`, `S16`, `U32`, `S32`, `F32`, `BOOL`, `U64`, `S64`, `F64` and `STRING`.

- `word_order` (32- and 64-bit types) says which register holds the most significant part; `byte_order` swaps the two bytes of every register. Together they give the ABCD, CDAB, BADC and DCBA layouts tabulated in @ref mogbus_point_t "the point struct". The station uses the defaults (big-endian words and bytes, the common case).
- Decoded access goes through a `double`, so `u64` and `s64` above 2^53 round in `value`, @ref mogbus_device_get_value "mogbus_device_get_value()" and ramps; the raw register functions are exact.
- Code built against an older header keeps working when it zero-initialises the struct, because fields were only ever appended.

## A read-only string

The site name is a string point: `length` registers of two ASCII characters, holding or input table only, initial `text` copied (at most `2 * length` bytes, NUL padded). It is one more entry of the same array, with `read_only` set:

```c
{ .space = MOGBUS_HOLDING, .address = HOLD_SITE, .type = MOGBUS_TYPE_STRING, .length = 8,
  .text = "NORTH-01", .read_only = true },
```

`read_only` (coils and holding registers only) makes every Modbus write that touches the point fail with exception 02, the same as `(access read-only)` in a config. The self-test (a mode of the tutorial program that sends requests to its own server, see [Run it](library-start.md#run-it)) tries to write the site name with function code 16 and prints:

```text
  ok   FC 16 on the read-only site name: exception 02
```

Host code can still change a read-only point, which is what lets the station update things clients must not write; [host writes](library-simulate.md) shows how.

## Behaviours

Not everything needs the host to move it. A point of `kind = MOGBUS_POINT_RAMP` follows a ramp over time, evaluated when it is read, `MOGBUS_POINT_SINE` follows a sine wave, `MOGBUS_POINT_LAG` a first-order lag towards a goal, and `MOGBUS_POINT_CLOCK` shows a field of the wall clock. `noise` and `degradation` modify a static, ramp, sine or lag value. All of them mean what the config forms of the same names mean ([ramp](../config/behaviours/ramp.md), [sine](../config/behaviours/sine.md), [lag](../config/behaviours/lag.md), [noise](../config/behaviours/noise.md), [degradation](../config/behaviours/degradation.md), [clock](../config/behaviours/clock.md)). In the station, the inlet temperature (input 6) climbs from 12 to 18 degrees in steps of 0.5 every second and bounces back, and input 20 shows the current minute of the hour in UTC:

```c
{ .space = MOGBUS_INPUT, .address = IN_INLET_TEMP, .type = MOGBUS_TYPE_F32, .kind = MOGBUS_POINT_RAMP,
  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = MOGBUS_RAMP_BOUNCE } },
{ .space = MOGBUS_INPUT, .address = IN_CLOCK_MINUTE, .type = MOGBUS_TYPE_U16, .kind = MOGBUS_POINT_CLOCK,
  .clock_field = MOGBUS_CLOCK_MINUTE, .clock_utc = true },
```

`mode` is `MOGBUS_RAMP_WRAP`, `BOUNCE` or `HOLD`. A clock point needs an integer register type (`MOGBUS_CLOCK_UNIX` needs 32 bits). Every behaviour stops being automatic if something writes it: a client write turns it into a static value, and a host @ref mogbus_device_set_value "mogbus_device_set_value()" makes it host-owned.

The other behaviours are a struct each in the point. This outflow wanders around 40 m3/h with some gaussian noise, and this motor current follows the "pump running" bit with a lag (a `gain` of 0 means 1, and `every_ms` of 0 means 1000):

```c
{ .space = MOGBUS_INPUT, .address = 2, .type = MOGBUS_TYPE_F32, .kind = MOGBUS_POINT_SINE,
  .sine = { .offset = 40, .amplitude = 6, .period_ms = 120000 },
  .noise = { .amplitude = 0.8, .every_ms = 500, .gaussian = true } },
{ .space = MOGBUS_INPUT, .address = 4, .type = MOGBUS_TYPE_U16, .kind = MOGBUS_POINT_LAG,
  .lag = { .target_is_point = true, .target_space = MOGBUS_DISCRETE, .target_address = 2,
           .tau_ms = 1500, .gain = 120 } },
```

A lag follows either a constant (`.target`) or another point. The followed point may be added before or after the lag, and one that does not exist reads as 0; a point cannot follow itself. `degradation` ages a sensor: `.degradation = { .after_ms = 3600000, .drift_per_hour = 6, .has_fail = true, .fail_after_ms = 21600000 }` drifts after an hour and fails reads with exception 04 after six. @ref mogbus_device_add_point "mogbus_device_add_point()" rejects what the config loader would reject (a period outside 1 to 86400000, a negative noise amplitude, noise on a bit, a point that follows itself, ...), and @ref mogbus_device_point_at "mogbus_device_point_at()" reports the parameters back.

## Faults

A fault changes what the device does with an answer: it arrives late, never arrives, becomes an exception, is corrupted, closes the connection, restarts the device or makes the sensors fail. A @ref mogbus_fault_t "mogbus_fault_t" has the options of the config `(fault ...)` form ([reference](../config/faults/index.md)); start from @ref mogbus_fault_defaults "mogbus_fault_defaults()" and set what the kind needs:

```c
mogbus_fault_t busy = mogbus_fault_defaults(MOGBUS_FAULT_EXCEPTION);

busy.code = 6;      /* server device busy */
busy.percent = 30;  /* three answers in ten */
if (mogbus_device_set_fault(dev, MOGBUS_FAULT_EXCEPTION, &busy) != MOGBUS_OK)
	fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
```

@ref mogbus_device_set_fault "mogbus_device_set_fault()" replaces the fault of that kind (from a config or an earlier call) and takes effect with the next request; @ref mogbus_device_clear_fault "mogbus_device_clear_fault()" removes it (`MOGBUS_ERR_INVALID` when that kind is not set). A fixed, repeatable failure uses a schedule instead of a percent: set `schedule_count` (at most `MOGBUS_FAULT_MAX_STEPS`) and the `after_ms` and `count` of each step, and leave `percent` at 0. The call fails with `MOGBUS_ERR_INVALID` for what the config loader would reject, and for a fault that a server already serving the device cannot honour (`disconnect` on UDP or serial, `checksum` corruption on Modbus TCP or UDP); a server created later is not checked. Faults set this way are listed by @ref mogbus_device_info "mogbus_device_info()" like the ones of a config, and the HTTP control API ([step 5 of the tutorial](../tutorial/tutorial-faults.md)) sets and clears the same faults from outside.

### Custom faults

The built-in faults only alter the response. A custom fault is a handler of yours that runs before a matching request is processed, so it can change the values the request then reads, for example to break a relation between two points. A @ref mogbus_custom_fault_t "mogbus_custom_fault_t" has a name, a trigger (`percent`, `every` and `fire`, or a schedule), optional function code filters, a target (the whole device, or one point) and the handler `fn` with your own `user` pointer; start from @ref mogbus_custom_fault_defaults "mogbus_custom_fault_defaults()". This example keeps holding 1 at the value of holding 0 except while the fault fires, when holding 1 holds a frozen value:

```c
typedef struct { uint16_t frozen; } station_t;

/* Called for every request that touches holding 1, before it is processed. */
static mogbus_result_t
decouple(void* user, mogbus_device_t* dev, const mogbus_fault_target_t* target,
         const mogbus_access_t* access, bool fired)
{
	station_t* station = user;
	uint16_t   source  = 0;

	if (fired)   /* the fault is on: holding 1 keeps its own value */
		return mogbus_device_write(dev, MOGBUS_HOLDING, 1, 1, &station->frozen);
	/* the fault is off (or just ended): holding 1 follows holding 0 again */
	if (mogbus_device_read(dev, MOGBUS_HOLDING, 0, 1, &source) != MOGBUS_OK)
		return MOGBUS_ERR_INVALID;
	return mogbus_device_write(dev, MOGBUS_HOLDING, 1, 1, &source);
}

static station_t station = { .frozen = 777 };
mogbus_custom_fault_t fault = mogbus_custom_fault_defaults();

snprintf(fault.name, sizeof(fault.name), "decouple");
fault.target.kind          = MOGBUS_FAULT_TARGET_POINT;
fault.target.point.space   = MOGBUS_HOLDING;
fault.target.point.address = 1;   /* the first address of a configured point */
fault.every                = 4;   /* the first of every four requests that touch it fires */
fault.fn                   = decouple;
fault.user                 = &station;
if (mogbus_device_set_custom_fault(dev, &fault) != MOGBUS_OK)
	fprintf(stderr, "%s\n", mogbus_last_error(ctx));
```

The handler is called for every matching request, with `fired` telling whether the trigger fired, so it can undo what it did when the fault stops firing. A request matches when it passes the function code filter and, for a device target, the address filter (`address_filter`, `address_first`, `address_last`), or, for a point target, when it reads or writes the point's table and addresses. A request that does not match never advances the trigger and never calls the handler. Requests without a table range (diagnostics, identification, file records, FIFO, CANopen, user function codes) only match a device target without an address filter. Broadcasts, devices in listen-only mode and gateway devices never decide a custom fault.

The handler runs on the thread that steps the server, with the context lock held, so it must not block or step or close the server. It may call the other `mogbus_device_*` functions on the device; they take the host path, so no hook or point action runs, and a write behaves like a host write. `access` describes the request (`values` and `data` are NULL, because the request is not processed yet). The request is always served normally afterwards; when `fired` is true and the handler returns something other than `MOGBUS_OK`, one line is logged at the debug level. Custom faults run in install order, before the built-in faults are decided.

@ref mogbus_device_set_custom_fault "mogbus_device_set_custom_fault()" replaces the custom fault of the same name (its trigger progress restarts) or adds one (a device has at most `MOGBUS_CUSTOM_FAULT_MAX`) and takes effect with the next request. It fails with `MOGBUS_ERR_INVALID` for an invalid fault, a missing handler, a point target that is not the first address of a configured point, a full table, and when it is called from inside a custom fault handler (so is @ref mogbus_device_clear_custom_fault "mogbus_device_clear_custom_fault()"). The latter removes one by name (an unknown name is `MOGBUS_ERR_INVALID`), and @ref mogbus_device_custom_fault_count "mogbus_device_custom_fault_count()" with @ref mogbus_device_custom_fault_at "mogbus_device_custom_fault_at()" lists the custom faults of a device, `fn` and `user` as you set them (`fn` is NULL for a fault that comes from a config). A config can describe custom faults with statements instead of a handler: see the [`(fault (kind custom) ...)` form](../config/faults/custom.md).

## Machines and actions in code

A config file has [machines](../config/machines/index.md) and [point actions](../config/actions/index.md) so that it can hold some logic without code. A program already has code, so it gets the same effects with [hooks](library-hooks.md), functions of yours that mogbus calls on a Modbus client request, and with its own step loop. A machine and an action run at the moment a request arrives, and so does an access hook:

```c
/* Runs before every client request: what an on-read action and a machine of a config would do. */
static uint8_t
before_access(void* user, mogbus_device_t* dev, const mogbus_access_t* access)
{
	uint16_t count = 0;
	double level = 0;

	(void)user;
	if (access->kind != MOGBUS_ACCESS_READ ||
	    access->target != MOGBUS_TARGET_TABLE)
		return 0;
	/* (holding 20 (on-read (set! self (+ self 1)))): a counter that grows at every client read. */
	if (access->space == MOGBUS_HOLDING &&
	    access->address <= 20 && access->address + access->count > 20 &&
	    mogbus_device_read(dev, MOGBUS_HOLDING, 20, 1, &count) == MOGBUS_OK)
	{
		count += 1;
		mogbus_device_write(dev, MOGBUS_HOLDING, 20, 1, &count);
	}
	/* A machine whose on-tick sets the high-level alarm: (set! (discrete 0) (> (input 0) 4)). */
	if (access->space == MOGBUS_DISCRETE &&
	    mogbus_device_get_value(dev, MOGBUS_INPUT, 0, &level) == MOGBUS_OK)
		mogbus_device_set_value(dev, MOGBUS_DISCRETE, 0, level > 4);
	return 0;	/* or an exception code to refuse the request */
}
```

```c
if (mogbus_device_set_access_hook(dev, before_access, NULL) != MOGBUS_OK)
	fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
```

What a config writes in its own language, and what a program uses instead:

| Config | C |
|---|---|
| [`on-read`](../config/actions/on-read.md) action | access hook with `kind` read, before the answer is built |
| `set!` of a point in an action (the point stays writable by clients) | @ref mogbus_device_write "mogbus_device_write()" |
| [`on-write`](../config/actions/on-write.md) action, machine [`on-write`](../config/machines/on-write.md) | written hook (@ref mogbus_device_set_written_hook "mogbus_device_set_written_hook()"), after the write is stored; the access hook can also refuse the write with an exception, which an action cannot |
| action `var` and [`param`](../config/actions/param.md), machine `var` | variables of your program, reached through the hook's `user` pointer |
| machine states, `on-tick`, `transition` with `when` or `after-ms`, `elapsed-ms` | the access hook (at request time, like a machine) or your loop around @ref mogbus_server_step "mogbus_server_step()"; time from @ref mogbus_now_ms "mogbus_now_ms()" |
| `set!` of a point in a machine (the machine owns it: client writes answer exception 02) | @ref mogbus_device_set_value "mogbus_device_set_value()" makes the point host-owned the same way |
| machine [state faults](../config/machines/state-fault.md) | @ref mogbus_device_set_fault "mogbus_device_set_fault()" and @ref mogbus_device_clear_fault "mogbus_device_clear_fault()" when your state changes |
| [`remote-write`](../config/remote/remote-write.md), [`remote-read`](../config/remote/remote-read.md) | @ref mogbus_remote_write "mogbus_remote_write()", @ref mogbus_remote_read "mogbus_remote_read()" ([remotes](library-remotes.md)); neither blocks, so a hook may call them |
| [`remote-ok?`](../config/remote/remote-ok.md), [`remote-age-ms`](../config/remote/remote-age-ms.md) | @ref mogbus_remote_info "mogbus_remote_info()" |
| [`function-code`](../config/device/function-code.md) patterns | @ref mogbus_device_add_function_code "mogbus_device_add_function_code()" with a callback |

Hooks run on the thread that steps the server, with the context locked: keep them short and never block. Like actions, they run only for Modbus client requests, so the host writes they make do not call them again. A device that comes from a config file keeps its machines and actions, and a program may add hooks to it as well; @ref mogbus_device_action_at "mogbus_device_action_at()" and @ref mogbus_device_set_action_param "mogbus_device_set_action_param()" inspect and tune the actions of a loaded config. [Step 3 of the tutorial](../tutorial/tutorial-simulate.md) builds the same pump station with machines in a config and with a hook in C and Python.

## Gateway devices

A gateway device (config: [`(gateway ...)`](../config/device/gateway.md)) has no tables of its own: every request it receives, of any function code (user-defined codes and FC 08 included), is forwarded as is to a [remote](library-remotes.md), a real PLC of the context, and the PLC's reply goes back to the client. Declare the remote first, then point the device at it:

```c
mogbus_client_options_t plc = mogbus_client_options_defaults();

plc.host = "192.168.1.20";
plc.timeout_ms = 500;
mogbus_context_add_remote(ctx, "plc", &plc, 1);
if (mogbus_device_set_gateway(dev, "plc", 0) != MOGBUS_OK)	/* 0: send the unit id of each request */
	fprintf(stderr, "error: %s\n", mogbus_last_error(ctx));
```

```python
ctx.add_remote("plc", host="192.168.1.20", timeout_ms=500)
dev.set_gateway("plc")           # unit=0: send the unit id of each request; set_gateway(None) turns it off
```

- The unit id sent to the PLC is the one given to @ref mogbus_device_set_gateway "mogbus_device_set_gateway()", or the unit of the client's request when it is 0.
- The server never blocks: the connection of the client waits for the reply (it reads no next request and is not closed as idle meanwhile), every other connection and server of the context keeps being served.
- The PLC's exceptions pass through unchanged. When the PLC does not answer within the remote's `timeout-ms` (and retries) the client gets exception 0x0B, when it cannot be reached or answers garbage 0x0A, and when the remote's queue of 16 requests, shared with actions and [`mogbus_remote_write()`](library-remotes.md), is full 0x06.
- The [faults](#faults) of the gateway device apply to the forwarded reply like to a local one: they are decided when the reply is ready, the request is always forwarded, and a delay counts from the moment the PLC's reply arrived. The request is recorded by the metrics and the access log when it completes.
- A gateway device has no points, machines or user-defined function codes: @ref mogbus_device_add_point "mogbus_device_add_point()" and @ref mogbus_device_add_function_code "mogbus_device_add_function_code()" fail on it, and @ref mogbus_device_set_gateway "mogbus_device_set_gateway()" fails on a device that has any. @ref mogbus_device_info "mogbus_device_info()" reports the remote in `gateway` and `gateway_unit`.
- Every mode forwards. A connection (`tcp`, `rtu-tcp`, `ascii-tcp`) waits for the reply before it reads its next request, like for a delayed reply, and a serial line (`rtu`, `ascii` on a PTY, device or fd) handles one forwarded request at a time: frames that arrive while it waits are ignored (logged at debug level, not counted as communication errors) and a broadcast (unit 0) is not forwarded, it keeps its usual no-reply behaviour. The datagram modes (`udp`, `rtu-udp`, `ascii-udp`) keep up to 8 forwarded requests per server at once, each remembering its client; a ninth gets exception 0x06 until one completes.

## File records and a FIFO

Two more stores serve function codes that are not tables. At the end of `build_device()`, the program adds the event log as file 1 with records 1 to 100 (`zeros` is an array of 100 zero registers, the initial content), and a FIFO queue at pointer address 0 for the level history:

```c
error = mogbus_device_add_file_record(st->dev, LOG_FILE, 1, LOG_RECORDS, zeros);
return error != MOGBUS_OK ? error : mogbus_device_add_fifo(st->dev, FIFO_ADDRESS, 0, NULL);
```

@ref mogbus_device_add_file_record "mogbus_device_add_file_record()" adds the file records (clients read them with FC 14 and write them with FC 15), and @ref mogbus_device_add_fifo "mogbus_device_add_fifo()" adds the queue (clients read it with FC 18); the last two arguments are the initial number of values and their array, here none. A file holds records numbered up to 9999, added in ranges of 1 to 126 records that must not overlap (at most 16 files and 64 ranges per file); a FIFO holds up to 31 values, and storage always has room for all 31 so it can grow later. CANopen objects for FC 2B/0D work the same way with @ref mogbus_device_add_canopen_object "mogbus_device_add_canopen_object()". [Step 4](library-hooks.md) fills and guards these.

## Building the device from a config file

The same station can be written as a config file (see [the tutorial](../tutorial/tutorial-start.md)). @ref mogbus_load_config "mogbus_load_config()" adds the devices of a file to the context and remembers its `(server ...)` section; on failure the context is unchanged and `mogbus_last_error(ctx)` says why. @ref mogbus_load_config_text "mogbus_load_config_text()" does the same with the text of a config already in memory (an editor buffer, a string in a test). Everything a config describes, a program can also build: points and behaviours with @ref mogbus_device_add_point "mogbus_device_add_point()", faults with @ref mogbus_device_set_fault "mogbus_device_set_fault()", user-defined function codes with @ref mogbus_device_add_function_code "mogbus_device_add_function_code()", and what machines and actions do with hooks ([above](#machines-and-actions-in-code)). Code-built and loaded devices can be mixed in one context.

The tutorial program takes `--config FILE`. `main()` loads the file before it builds the station, so the station is added next to the devices of the file. In the excerpt, `config` is the path from the command line, `options` the server options the program will use (step 2) and `from_config` a temporary of the same type:

```c
if (mogbus_load_config(ctx, config) != MOGBUS_OK) { ... }
printf("loaded %s: %zu device(s)\n", config, mogbus_device_count(ctx));
if (mogbus_config_server_options(ctx, &from_config) == MOGBUS_OK)
    options = from_config;       /* the file's (server ...) section as options */
```

@ref mogbus_config_server_options "mogbus_config_server_options()" fails when the file has no `(server ...)` section; otherwise it fills a @ref mogbus_server_options_t "mogbus_server_options_t", so a harness can reuse the transport settings of a profile. Run the self-test with the two-device profile shipped in the repository, and move the station to unit 10 because the profile already owns units 1 and 2:

```bash
./pump_station --self-test --unit 10 --config profiles/two-devices.scm
```

```text
loaded profiles/two-devices.scm: 2 device(s)
device "Pump station", unit 10: 3 holding, 6 input, 1 coil, 3 discrete points
serving 3 device(s) on 127.0.0.1:41347
```

@ref mogbus_device_set_any_unit "mogbus_device_set_any_unit()" makes one device answer every unit id nobody else has, like `(any-unit on)`.

