# Devices and points in C and Python

In this chapter we build the pumping-station device with the C library. We create a context, add the device, describe its points (strings, ramps, a clock field), give it faults, an event log and a FIFO, and then see how the same device looks when it comes from a config file.

## Context and device

Everything the library allocates belongs to a context. We create one with @ref elk_create "elk_create()" and release it with @ref elk_destroy "elk_destroy()". Memory comes from an arena the context owns, so there is no per-device free, and the library never calls `malloc`.

A context holds up to `ELK_MAX_DEVICES` devices. Each device has at most one unit id, which is the address a client puts in its requests; a device without one only simulates, and no endpoint serves it.

In the tutorial program, `main()` creates the context, and `build_device()` adds the device and stores the handle in `st->dev` (`unit` is 1 unless `--unit` says otherwise):

```c
elk_t* ctx = NULL;
elk_create(&ctx);                /* in main() */
...
error = elk_add_device(ctx, &(elk_device_t){ .name = "pump-station", .ids = { ELK_MODBUS_UNIT(unit) } });
```

```python
with elk.Context() as ctx:
    dev = ctx.add_device(1, "pump-station")
```

In Python a \ref elk::core::Context "Context" is a context manager, so everything is released on exit. \ref elk::core::Context::add_device "Context.add_device()" takes a name and the protocol ids of the device and returns a \ref elk::core::Device "Device", the handle every later call uses. The ids are a \ref elk::core::ProtocolIds "ProtocolIds" whose Modbus unit id is the address a client puts in its requests, or just the unit id; `None` makes a device with no unit id, which only simulates. `ProtocolIds.device(unit_id, "/prefix")` builds the ids of a device and `ProtocolIds.point(space, address, "/topic")` those of a point. \ref elk::core::Context::remove_device "Context.remove_device()" removes a device that no open endpoint serves; the `Device` object raises `ElkError` afterwards, and its unit id and name can be used again.

Every fallible call returns an @ref elk_result_t "elk_result_t": `ELK_OK`, or the reason it failed. A call that makes an object (@ref elk_create "elk_create()", @ref elk_add_endpoint "elk_add_endpoint()", @ref elk_client_open "elk_client_open()") hands it back through its last parameter, and sets that parameter to NULL on failure.

@ref elk_add_device "elk_add_device()" fails when the name is too long or has characters other than lowercase letters, digits and `-`, and when the context already has 16 devices. The context keeps the text of the failure: @ref elk_last_error "elk_last_error(ctx)". That is why `build_device()` returns what `elk_add_device()` returned.

Its second parameter is an @ref elk_device_t "elk_device_t", the same value a device of @ref elk_build "elk_build()" is described by, so `points`, `endpoints`, `faults` and the rest can go in the same call; the sections below add them one at a time with `elk_device_add_*()`, which also work later, by device name. The call is all or nothing: a device that fails to build is not added.

## Points

A point is an @ref elk_point_t "elk_point_t". We zero-initialise it and set only what we need.

Its protocol ids live in `ids`, an array of @ref elk_id_t "elk_id_t" with one entry per protocol, in any order. `ELK_MODBUS_POINT(space, address)` is the Modbus mapping and `ELK_MQTT(topic)` the MQTT topic. A zeroed entry has `ELK_PROTOCOL_NONE` and is no id. The same entries address a device: `ELK_MODBUS_UNIT(unit)` is the unit id (a device without one has no `ELK_PROTOCOL_MODBUS` entry) and `ELK_MQTT(prefix)` the MQTT prefix.

A zeroed point is a static 0 of type u16 with no id, so a bit point needs `type = ELK_TYPE_BOOL` and a point a client reaches needs a Modbus id. The start value goes in the member of `value` that matches `type` (`value.as_u16`, `value.as_s32`, `value.as_f32`, `value.as_bool`, ...). A string uses `text`.

A mapped point is readable by Modbus clients, and a coil or a holding register is writable, unless `access` says otherwise (`ELK_POINT_READ_ONLY`, `ELK_POINT_WRITE_ONLY` or `ELK_POINT_PRIVATE`; the zero value, `ELK_POINT_READ_WRITE`, is the default).

`name` is required: 1 to 63 lowercase letters, digits or `-`, unique on the device. It is the key of the point, and it names it for humans and for MQTT, like `(point "NAME" ...)` in a config. A point with no `ELK_PROTOCOL_MODBUS` id is unmapped: only the host sees it, by name, with @ref elk_device_read "elk_device_read()" and @ref elk_device_write "elk_device_write()". (`on_read` and `on_write` need a mapping.)

`build_device()` lists the station's points as an array of designated initializers and adds them in a loop with @ref elk_device_add_point "elk_device_add_point()". Here are four of them: the setpoint (a float32 starting at 2.5), the mode (a u16 starting at auto), the run command (a coil) and the run seconds (a u32):

```c
{ .name = "setpoint", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, HOLD_SETPOINT) },
  .type = ELK_TYPE_F32, .value.as_f32 = 2.5 },
{ .name = "mode", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, HOLD_MODE) },
  .type = ELK_TYPE_U16, .value.as_u16 = MODE_AUTO },
{ .name = "run", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_COIL, COIL_RUN) },
  .type = ELK_TYPE_BOOL },
{ .name = "run-seconds", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, IN_RUN_SECONDS) },
  .type = ELK_TYPE_U32 },
```

`MODE_AUTO` is the program's own constant for mode 1. The loop that adds the whole array stops at the first failure:

```c
for (size_t i = 0; i < sizeof(points) / sizeof(points[0]); i++)
{
	error = elk_device_add_point(st->ctx, st->device, &points[i]);
	if (error != ELK_OK)
		return error;
}
```

```python
def build_station(ctx):
    dev = ctx.add_device(1, "pump-station")

    dev.add_point("holding", SETPOINT, "f32", 2.5)                      # level setpoint, m
    dev.add_point("holding", MODE, "u16", AUTO)
    dev.add_point("holding", SITE_NAME, "string", length=8, text="NORTH-01", access="read-only")
    dev.add_point("coil", RUN_COMMAND, "bool", 0)                       # pump run command (manual mode)
    for address in (HIGH_ALARM, LOW_ALARM, RUNNING):
        dev.add_point("discrete", address, "bool", 0)
    dev.add_point("input", LEVEL, "f32", 2.0)                           # tank level, m
    dev.add_point("input", OUTFLOW, "f32", 0.0)                         # m3/h
    dev.add_point("input", CURRENT, "u16", 0)                           # motor current, 0.1 A
    dev.add_point("input", RUN_SECONDS, "u32", 0)                       # pump run seconds
    dev.add_point("input", INFLOW, "f32", word_order="low-first",
                  ramp={"from": 20, "to": 60, "step": 4, "every_ms": 1000, "mode": "bounce"})
    return dev
```

That positional Python form (table, address, type, value) still works. The named form follows the config's [`(point "NAME" ...)`](../config/points/point.md) and is the one to use in new code: the name comes first, `modbus=(space, address)` maps the point into a table, `access=` is the `(access ...)` option (a \ref elk::core::PointAccess "PointAccess" or its name), `mqtt=` publishes the point under the device's prefix (set with `Device.set_mqtt_prefix()`), and `ids=` passes the same thing as a \ref elk::core::ProtocolIds "ProtocolIds", the form the C struct uses:

```python
dev.add_point("temperature", type="f32", value=3.14, modbus=("holding", 0), mqtt="/temperature", unit="degC")
# a numeric point can carry a range, checked when it is added; value is the start
dev.add_point("level", type="u16", value=37, modbus=("holding", 10), range=(10, 90))
dev.add_point("scratch")        # unmapped: host (by name) and MQTT only
dev.set_mqtt_prefix("/boiler")
```

A point with neither `modbus` nor `space`/`address` is unmapped (`Space.NONE`): it keeps its value in itself and no Modbus client can reach it; read and write it with `dev.get_value("scratch")` and `dev.set_value("scratch", 1.5)`. `on_read` and `on_write` need a mapping. In Python spaces, types and orders are plain strings (`"holding"`, `"f32"`, `"low-first"`), the enum members (\ref elk::core::Space "Space", \ref elk::core::ValueType "ValueType") work as well, and a wrong name raises \ref elk::core::ElkError "ElkError" listing the valid ones. An `int` start value of a static `u64` or `s64` point is exact; decoded reads, ramps and the other numbers are floats, so integers above 2^53 round there (\ref elk::core::Device::read "Device.read()" is always exact).

A float32 or u32 occupies two registers. That is why the setpoint (holding 0-1) and the mode (holding 2) sit side by side without overlapping. The library rejects overlaps and addresses above 65535.

The types are `U16`, `S16`, `U32`, `S32`, `F32`, `BOOL`, `U64`, `S64`, `F64` and `STRING`. A few details are worth knowing:

- `word_order` (32- and 64-bit types) says which register holds the most significant part. `byte_order` swaps the two bytes of every register. Together they give the ABCD, CDAB, BADC and DCBA layouts tabulated in @ref elk_point_t "the point struct". The station uses the defaults, big-endian words and bytes.
- Decoded access goes through a `double` inside the library. A `u64` or `s64` above 2^53 therefore rounds in `value`, in @ref elk_device_read "elk_device_read()" and in ramps. The raw register functions are exact, and so is the start value of a static point given in `value.as_u64` or `value.as_s64`.
- Code built against an older header keeps working if it zero-initialises the struct, because fields are only ever appended.

## A read-only string

The site name is a string point. It has `length` registers of two ASCII characters each, lives in the holding or input table only, and starts with `text` (at most `2 * length` bytes, NUL padded). It is one more entry of the same array, with `access` set to `ELK_POINT_READ_ONLY`:

```c
{ .name = "site-name", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, HOLD_SITE) },
  .type = ELK_TYPE_STRING, .length = 8, .text = "NORTH-01", .access = ELK_POINT_READ_ONLY },
```

`ELK_POINT_READ_ONLY` (coils, holding registers and points without a Modbus id) makes every Modbus write that touches the point fail with exception 02, `ELK_POINT_WRITE_ONLY` makes reads fail the same way, and `ELK_POINT_PRIVATE` does both. A config gets the same result from `(access read-only)`, `(access write-only)` and `(access private)`.

The tutorial program has a self-test mode that sends requests to its own endpoint (see [Run it](library-start.md#run-it)). It tries to write the site name with function code 16 and prints:

```text
  ok   FC 16 on the read-only site name: exception 02
```

Host code can still change a read-only point. That is how the station updates values clients must not write; [host writes](library-simulate.md) shows how.

## Behaviours

Not every value needs the host to move it. A point can follow a behaviour, which is evaluated when the point is read:

- `kind = ELK_POINT_RAMP` follows a ramp over time.
- `ELK_POINT_SINE` follows a sine wave.
- `ELK_POINT_LAG` follows a first-order lag towards a goal.
- `ELK_POINT_CLOCK` shows a field of the wall clock.

`noise` and `degradation` modify a static, ramp, sine or lag value. Each behaviour means what the config form of the same name means: [ramp](../config/behaviours/ramp.md), [sine](../config/behaviours/sine.md), [lag](../config/behaviours/lag.md), [noise](../config/behaviours/noise.md), [degradation](../config/behaviours/degradation.md) and [clock](../config/behaviours/clock.md).

In the station, the inlet temperature (input 6) climbs from 12 to 18 degrees in steps of 0.5 every second and bounces back. Input 20 shows the current minute of the hour in UTC:

```c
{ .name = "inlet-temp", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, IN_INLET_TEMP) },
  .type = ELK_TYPE_F32, .kind = ELK_POINT_RAMP,
  .ramp = { .from = 12, .to = 18, .step = 0.5, .every_ms = 1000, .mode = ELK_RAMP_BOUNCE } },
{ .name = "clock-minute", .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, IN_CLOCK_MINUTE) },
  .type = ELK_TYPE_U16, .kind = ELK_POINT_CLOCK,
  .clock.field = ELK_CLOCK_MINUTE, .clock.utc = true },
```

A ramp `mode` is `ELK_RAMP_WRAP`, `BOUNCE` or `HOLD`. A clock point needs an integer register type, and `ELK_CLOCK_UNIX` needs 32 bits.

A behaviour stops being automatic as soon as something writes the point. A client write turns it into a static value, and a host @ref elk_device_write "elk_device_write()" makes it host-owned. @ref elk_device_release "elk_device_release()" lets go of it: the point returns to its configured behaviour and initial value (a machine that drives it keeps driving it), and client writes work again. @ref elk_point_info_t::pinned "elk_point_info()" says whether a point is held. A device restart releases every point.

The other behaviours are a struct each in the point. The outflow below wanders around 40 m3/h with some gaussian noise. The motor current follows the "pump running" bit with a lag (a `gain` of 0 means 1, and an `every_ms` of 0 means 1000):

```c
{ .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 2) }, .type = ELK_TYPE_F32, .kind = ELK_POINT_SINE,
  .sine = { .offset = 40, .amplitude = 6, .period_ms = 120000 },
  .noise = { .amplitude = 0.8, .every_ms = 500, .gaussian = true } },
{ .ids = { ELK_MODBUS_POINT(ELK_MODBUS_INPUT, 4) }, .type = ELK_TYPE_U16, .kind = ELK_POINT_LAG,
  .lag = { .target_point = "running", .tau_ms = 1500, .gain = 120 } },
```

```python
# The inlet flow ramps 20..60 and bounces; a clock point shows the minute of the hour.
dev.add_point("input", 6, "f32", ramp={"from": 12, "to": 18, "step": 0.5, "every_ms": 1000, "mode": "bounce"})
# Outflow in m3/h: 40 plus or minus 6 over a two-minute period, with some gaussian noise.
dev.add_point("input", 2, "f32", sine=elk.Sine(40, 6, 120000),
              noise=elk.Noise(0.8, every_ms=500, distribution="gaussian"))
# Motor current in tenths of an ampere: follows the "pump running" bit, 63% of the gap every 1.5 s.
dev.add_point("input", 4, "u16", lag=elk.Lag("discrete-2", 1500, gain=120))
# A sensor that drifts after an hour and fails its reads (exception 04) after six.
dev.add_point("input", 8, "u16", 500,
              degradation=elk.Degradation(after_ms=3_600_000, drift_per_hour=6, fail_after_ms=21_600_000))
```

In Python the behaviours are arguments of `add_point()` (a dict with the same keys works as well): `ramp`, and the classes \ref elk::core::Sine "Sine", \ref elk::core::Lag "Lag", \ref elk::core::Noise "Noise" and \ref elk::core::Degradation "Degradation". A `Lag` target is a number, or the `(table, address)` of the point to follow; a point has one of `ramp`, `sine`, `lag` and `clock`. `word_order="low-first"` makes a float32 send its low register first, and `byte_order="little"` would swap the bytes of every register as well. \ref elk::core::Device::release "Device.release()" lets go of a point a client or the host pinned: it returns to its configured behaviour and initial value (`PointInfo.pinned` tells whether a point is held), and \ref elk::core::Device::points "Device.points()" reports the behaviours back in `PointInfo`.

A lag follows either a constant (`.target`) or another point. The followed point is named by `target_point`. It must be a mapped point that the device already has when the lag is added, so we add it first (@ref elk_device_add_point "elk_device_add_point()" refuses a lag whose target is missing, unmapped or the lag itself). @ref elk_point_info "elk_point_info()" reports the name back.

`degradation` ages a sensor. With `.degradation = { .after_ms = 3600000, .drift_per_hour = 6, .has_fail = true, .fail_after_ms = 21600000 }`, the point drifts after an hour and fails reads with exception 04 after six.

@ref elk_device_add_point "elk_device_add_point()" rejects what the config loader would reject: a period outside 1 to 86400000, a negative noise amplitude, noise on a bit, a point that follows itself, and so on. @ref elk_point_info "elk_point_info()" reports the parameters back in an @ref elk_point_info_t "elk_point_info_t", whose `driver` says whether a plain point is driven by its kind, by noise or by a machine (@ref elk_list "elk_list()" with `ELK_OBJECT_POINT` names the points of a device).

@ref elk_device_remove_point "elk_device_remove_point()" takes a point away by name at run time. Its addresses are free again (a client gets exception 02 there), the other points keep their order, and the name can be used again. It refuses a point a machine drives, a point another point's lag follows, and any device that has machines or point actions from a config, which name points by address. The point's memory stays in the device until the context is destroyed. An MQTT publisher republishes the device's other points once.

## Faults

A fault changes what the device does with an answer. The answer can arrive late, never arrive, become an error or be corrupted. The fault can also close the connection, restart the device or make the sensors fail.

An @ref elk_fault_t "elk_fault_t" has the options of the config `(fault ...)` form ([reference](../config/faults/index.md)). We start from a zeroed struct and set what the kind needs:

```c
elk_fault_t busy = { .kind = ELK_FAULT_ERROR };

busy.modbus_exception = 6;      /* server device busy */
busy.percent = 30;  /* three answers in ten */
if (elk_set_fault(ctx, &(elk_fault_owner_t){ ELK_OBJECT_DEVICE, "pump-station" }, &busy) != ELK_OK)
	fprintf(stderr, "error: %s\n", elk_last_error(ctx));
```

```python
dev.set_fault("error", code=6, percent=30)              # three answers in ten are "server device busy"
dev.set_fault("delay", delay_ms=800, percent=2)
dev.set_fault("sensor-disconnect", schedule=[(5000, 100)])  # fail 5 s after the start, for 100 requests
dev.clear_fault("error")
```

In Python \ref elk::core::Device::set_fault "Device.set_fault()" sets a fault with the options of the config `(fault ...)` form, replacing the fault of that kind, and \ref elk::core::Device::clear_fault "Device.clear_fault()" removes it (`ElkError` when the device has none of that kind). A schedule is a list of `(after_ms, count)` steps and excludes `percent`. A fault applies from the next request, and `ElkError` is raised for what the config loader would reject and for a fault that a running endpoint of the device cannot honour (`disconnect` on UDP or serial, `"corrupt-checksum"` on Modbus TCP or UDP). `Device.info().faults` lists the faults.

@ref elk_set_fault "elk_set_fault()" replaces the fault of the kind of the fault it is given (the three corrupt kinds are one slot), whether it came from a config or from an earlier call, and takes effect with the next request. The owner names the device (`ELK_OBJECT_DEVICE`); an [endpoint fault](library-endpoint-faults.md) is set with the same call and `ELK_OBJECT_ENDPOINT`. @ref elk_get_fault "elk_get_fault()" reads a fault back (`ELK_ERR_INVALID` when it is not set), which is how a program lists the faults of a device. @ref elk_clear_fault "elk_clear_fault()" removes a fault of a kind, and returns `ELK_ERR_INVALID` when that kind is not set.

A fixed, repeatable failure uses a schedule instead of a percent. We set `schedule_count` (at most `ELK_MAX_FAULT_STEPS`) and the `after_ms` and `count` of each step, and leave `percent` at 0.

The call fails with `ELK_ERR_INVALID` for what the config loader would reject. It also fails for a fault that an endpoint already serving the device cannot honour, such as `disconnect` on UDP or serial, or `ELK_FAULT_CORRUPT_CHECKSUM` on Modbus TCP or UDP. An endpoint created later is not checked.

Faults set this way show up in @ref elk_device_info "elk_device_info()" like the ones from a config. The HTTP control API ([step 5 of the tutorial](../tutorial/tutorial-faults.md)) sets and clears the same faults from outside.

### Custom faults

The built-in faults only alter the response. A custom fault is a handler of ours that runs before a matching request is processed. It can change the values the request then reads, for example to break a relation between two points.

An @ref elk_custom_fault_t "elk_custom_fault_t" has these parts:

- a name;
- a trigger: `percent`, `every` and `fire`, or a schedule;
- optional function code filters;
- a target: the whole device, or one point;
- the handler `fn`, with our own `user` pointer.

We start from a zeroed struct. The example below keeps holding 1 at the value of holding 0, except while the fault fires: then holding 1 holds a frozen value.

```c
typedef struct { uint16_t frozen; } station_t;

/* Called for every request that touches holding 1, before it is processed. */
static elk_result_t
decouple(void* user, elk_t* ctx, const char* device, const char* point,
         const elk_access_t* access, bool fired)
{
	station_t* station = user;
	uint16_t   source  = 0;

	if (fired)   /* the fault is on: holding 1 keeps its own value */
		return elk_modbus_device_write_registers(ctx, device, ELK_MODBUS_HOLDING, 1, 1, &station->frozen);
	/* the fault is off (or just ended): holding 1 follows holding 0 again */
	if (elk_modbus_device_read_registers(ctx, device, ELK_MODBUS_HOLDING, 0, 1, &source) != ELK_OK)
		return ELK_ERR_INVALID;
	return elk_modbus_device_write_registers(ctx, device, ELK_MODBUS_HOLDING, 1, 1, &source);
}

static station_t station = { .frozen = 777 };
elk_custom_fault_t fault = { 0 };

fault.name                 = "decouple";
fault.point                = "holding-1";   /* a mapped point of the device, by name; NULL for the whole device */
fault.every                = 4;   /* the first of every four requests that touch it fires */
fault.fn                   = decouple;
fault.user                 = &station;
if (elk_set_custom_fault(ctx, device, &fault) != ELK_OK)
	fprintf(stderr, "%s\n", elk_last_error(ctx));
```

```python
def decouple(dev, point, access, fired):
    if fired:
        dev.write("holding", 1, [777])                       # holding 1 keeps its own value
    else:
        dev.write("holding", 1, dev.read("holding", 0, 1))   # and follows holding 0 again

dev.set_custom_fault("decouple", decouple, point="holding-1", every=4)
dev.custom_faults()                  # [CustomFault(name="decouple", handler=<function decouple>, ...), ...]
dev.clear_custom_fault("decouple")
```

In Python the handler gets four things: the `Device`, the point name (None for a whole-device fault), the `Access` of the matching request (`values` is None) and `fired`. It is called for every matching request, fired or not, so it can undo what it did. It returns None for success, or a `Status` or int (not 0) for a failure; an exception it raises is printed with its traceback and counts as a failure. The request is served normally either way. It runs on the thread that steps the endpoint with the context lock held, so it must not block; the lock is reentrant, so it may call the methods of its device (host path: no hook, point callback or point action runs), but calling `set_custom_fault()` or `clear_custom_fault()` from a handler raises `ElkError`. The options are the trigger (`percent`, or `every` with `fire`, or `schedule`), `function_codes` and `address` filters (an address range needs a whole-device fault); a device has at most 4 custom faults and setting a name again replaces it. \ref elk::core::Device::custom_faults "Device.custom_faults()" lists them as `CustomFault` objects.

The handler is called for every matching request, and `fired` tells whether the trigger fired. That lets it undo what it did when the fault stops firing.

A request matches when it passes the function code filter and one more test. For a whole-device fault (`point` is NULL), the test is the address filter (`address_filter`, `address_first`, `address_last`). For a point fault, the request must read or write the point's table and addresses. A request that does not match never advances the trigger and never calls the handler.

Requests without a table range (diagnostics, identification, file records, FIFO, CANopen, user function codes) only match a whole-device fault without an address filter. Broadcasts, devices in listen-only mode and gateway devices never decide a custom fault.

Some rules for the handler:

- It runs on the thread that steps the endpoint, with the context lock held. It must not block, and it must not step or close the endpoint.
- It may call the other `elk_device_*` functions on the device. They take the host path, so no hook, point callback or point action runs, and a write behaves like a host write.
- `access` describes the request. Its `values` are NULL, because the request is not processed yet.
- The request is always served normally afterwards. When `fired` is true and the handler returns something other than `ELK_OK`, one line is logged at the debug level.
- Custom faults run in install order, before the built-in faults are decided.

@ref elk_set_custom_fault "elk_set_custom_fault()" replaces the custom fault of the same name (its trigger progress restarts) or adds a new one. A device has at most `ELK_MAX_CUSTOM_FAULTS`. The change takes effect with the next request.

The call fails with `ELK_ERR_INVALID` in these cases:

- the fault is invalid, or has no handler;
- `point` is not the first address of a configured point;
- the table is full;
- the call comes from inside a custom fault handler. The same is true of @ref elk_clear_custom_fault "elk_clear_custom_fault()".

That second function removes a fault by name, and an unknown name is `ELK_ERR_INVALID`. @ref elk_list "elk_list()" with `ELK_OBJECT_CUSTOM_FAULT` names the custom faults of a device, and @ref elk_custom_fault_info "elk_custom_fault_info()" reads one back with `fn` and `user` as we set them. `fn` is NULL for a fault that comes from a config.

A config can describe custom faults with statements instead of a handler: see the [`(fault (kind custom) ...)` form](../config/faults/custom.md).

## Machines and actions in code

A config file has [machines](../config/machines/index.md) and [point actions](../config/actions/index.md), so that it can hold some logic without code. A program already has code, so it gets the same effects another way:

- [hooks](library-hooks.md): device-wide access and written hooks, and per-point callbacks. These are functions of ours that elk calls on a Modbus client request, or when a client reads or writes one point.
- its own step loop.

A machine and an action run at the moment a request arrives, and so does a point's `on_read` callback, before the table value is served. Here is a callback that does what an on-read action and a machine would do in a config:

```c
/* Runs when a client reads the point: what an on-read action and a machine of a config would do. */
static uint8_t
before_read(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* access)
{
	uint16_t count = 0;
	elk_value_t level = { 0 };

	(void)user;
	(void)access;
	/* (point "counter" (id (modbus (holding 20))) (static 0)
	 *  (on-read (set! self (+ self 1)))): a counter that grows at every client read. */
	if (elk_modbus_device_read_registers(ctx, device, ELK_MODBUS_HOLDING, 20, 1, &count) == ELK_OK)
	{
		count += 1;
		elk_modbus_device_write_registers(ctx, device, ELK_MODBUS_HOLDING, 20, 1, &count);
	}
	/* A machine whose on-tick sets the high-level alarm: (set! (discrete 0) (> (input 0) 4)). */
	if (elk_device_read(ctx, device, "input-0", &level) == ELK_OK)
		elk_device_write(ctx, device, "discrete-0", &ELK_BOOL(level.value.as_f32 > 4), ELK_WRITE_HOST_OWNED);
	return 0;
}
```

```c
if (elk_set_hook(ctx, &(elk_hook_t){ .device = device, .point = "holding-20",
				       .phase = ELK_HOOK_BEFORE_READ, .fn = before_read }) != ELK_OK)
	fprintf(stderr, "error: %s\n", elk_last_error(ctx));
```

```python
def before_read(access):
    """Runs when a client reads the point: what an on-read action and a machine of a config would do."""
    dev.write("holding", 20, dev.read("holding", 20)[0] + 1)
    dev.set_value("discrete-0", dev.get_value("input-0") > 4)

dev.add_point("holding", 20, "u16", 0, on_read=before_read)
```

The table shows what a config writes in its own language, and what a program uses instead:

| Config | C | Python |
|---|---|---|
| [`on-read`](../config/actions/on-read.md) action | the point's `on_read` callback (@ref elk_set_hook "elk_set_hook()", `ELK_HOOK_BEFORE_READ`), before the table value is served, or the access hook (@ref elk_set_hook "elk_set_hook()" with no point) with `kind` read, before the answer is built | the point's `on_read` callback (`add_point(..., on_read=...)` or `Device.point_on_read()`), or the access hook (`Device.set_access_hook()`) with `kind` READ |
| `set!` of a point in an action (the point stays writable by clients) | @ref elk_modbus_device_write_registers "elk_modbus_device_write_registers()" | `Device.write()` |
| [`on-write`](../config/actions/on-write.md) action, machine [`on-write`](../config/machines/on-write.md) | the point's `on_write` callback (@ref elk_set_hook "elk_set_hook()", `ELK_HOOK_AFTER_WRITE`) or the written hook (`ELK_HOOK_AFTER_WRITE` with no point), after the write is stored; the access hook can also refuse the write with an exception, which an action and a callback cannot | the point's `on_write` callback (`add_point(..., on_write=...)` or `Device.point_on_write()`) or the written hook (`Device.set_written_hook()`); the access hook can also refuse the write |
| action `var` and [`param`](../config/actions/param.md), machine `var` | variables of your program, reached through the callback's or hook's `user` pointer | variables of your script |
| machine states, `on-tick`, `transition` with `when` or `after-ms`, `elapsed-ms` | your loop around @ref elk_step "elk_step()" (time from @ref elk_now_ms "elk_now_ms()"), or the access hook at request time, like a machine | your own loop (time from `time.monotonic()`), or the access hook at request time |
| `set!` of a point in a machine (the machine owns it: client writes answer exception 02) | @ref elk_device_write "elk_device_write()" makes the point host-owned the same way | `Device.set_value()` makes the point host-owned the same way |
| machine [state faults](../config/machines/state-fault.md) | @ref elk_set_fault "elk_set_fault()" and @ref elk_clear_fault "elk_clear_fault()" when your state changes | `set_fault()` and `clear_fault()` when your state changes |
| [`remote-write`](../config/remote/remote-write.md), [`remote-read`](../config/remote/remote-read.md) | @ref elk_remote_write "elk_remote_write()", @ref elk_remote_read "elk_remote_read()" ([remotes](library-remotes.md)); neither blocks, so a hook or callback may call them | `Context.remote_write()`, `Context.remote_read()`; neither blocks, so a hook or callback may call them |
| [`remote-ok?`](../config/remote/remote-ok.md), [`remote-age-ms`](../config/remote/remote-age-ms.md) | @ref elk_remote_info "elk_remote_info()" | `Context.remote()` |
| [`function`](../config/device/function.md) cases | @ref elk_device_add_function "elk_device_add_function()" with a callback | `add_function()` with a callback |

`Device.actions` and `set_action_param()` inspect and tune the actions of a loaded config in Python. Hooks and callbacks run on the thread that steps the endpoint, with the context locked, so we keep them short and never block in them. Like actions, they run only for Modbus client requests. The host writes they make do not call them again.

A device that comes from a config file keeps its machines and actions, and a program may add hooks or point callbacks to it as well. @ref elk_point_info "elk_point_info()" lists the actions of each point, and @ref elk_set_action_param "elk_set_action_param()" and @ref elk_get_action_param "elk_get_action_param()" tune their parameters by device, point, trigger and name.

[Step 3 of the tutorial](../tutorial/tutorial-simulate.md) builds the same pump station with machines in a config, and with hooks and callbacks in C and Python.

## Gateway devices

A gateway device (config: [`(gateway ...)`](../config/device/gateway.md)) has no tables of its own. Every request it receives, of any function code (user-defined codes and FC 08 included), is forwarded as is to a [remote](library-remotes.md), a real PLC of the context. The PLC's reply goes back to the client.

We declare the remote first, then point the device at it:

```c
elk_client_options_t plc = { 0 };

plc.link.tcp.address = "192.168.1.20";
plc.timeout_ms = 500;
elk_add_remote(ctx, "plc", &plc, &ELK_MODBUS_UNIT(1));
if (elk_modbus_device_set_gateway(ctx, device, &(elk_modbus_gateway_t){ .remote = "plc" }) != ELK_OK)	/* unit 0: send the unit id of each request */
	fprintf(stderr, "error: %s\n", elk_last_error(ctx));
```

```python
ctx.add_remote("plc", address="192.168.1.20", timeout_ms=500)
dev.set_gateway("plc")           # unit=0: send the unit id of each request; set_gateway(None) turns it off
```

What to expect from a gateway device:

- The unit id sent to the PLC is the `unit` of the @ref elk_modbus_gateway_t "elk_modbus_gateway_t" given to @ref elk_modbus_device_set_gateway "elk_modbus_device_set_gateway()" (or `modbus.gateway` of the device options), or the unit of the client's request when it is 0.
- The endpoint never blocks. The connection of the client waits for the reply: it reads no next request, and it is not closed as idle meanwhile. Every other connection and endpoint of the context keeps being served.
- The PLC's exceptions pass through unchanged. If the PLC does not answer within the remote's `timeout-ms` (and retries), the client gets exception 0x0B. If it cannot be reached or answers garbage, the client gets 0x0A. If the remote's queue of @ref ELK_MAX_REMOTE_QUEUE "16 requests" is full, the client gets 0x06. Actions and [`elk_remote_write()`](library-remotes.md) share that queue.
- The [faults](#faults) of the gateway device apply to the forwarded reply as they would to a local one. They are decided when the reply is ready, the request is always forwarded, and a delay counts from the moment the PLC's reply arrived. The metrics and the access log record the request when it completes.
- A gateway device has no points, machines or functions. @ref elk_device_add_point "elk_device_add_point()" and @ref elk_device_add_function "elk_device_add_function()" fail on it, and @ref elk_modbus_device_set_gateway "elk_modbus_device_set_gateway()" fails on a device that has any. @ref elk_device_info "elk_device_info()" reports the remote and its unit id in `modbus.gateway`.

Every transport forwards, each in its own way:

- A connection (`tcp`, `rtu-tcp`, `ascii-tcp`) waits for the reply before it reads its next request, as it does for a delayed reply.
- A serial line (`rtu`, `ascii` on a PTY, device or fd) handles one forwarded request at a time. Frames that arrive while it waits are ignored (logged at debug level, not counted as communication errors). A broadcast (unit 0) is not forwarded, and keeps its usual no-reply behaviour.
- The datagram transports (`udp`, `rtu-udp`, `ascii-udp`) keep up to 8 forwarded requests per endpoint at once, each remembering its client. A ninth gets exception 0x06 until one completes.

## File records and a FIFO

Two more stores serve function codes that are not tables. At the end of `build_device()`, the program adds the event log as file 1 with records 1 to 100 (`zeros` is an array of 100 zero registers, the initial content), and a FIFO queue at pointer address 0 for the level history:

```c
error = elk_modbus_device_add_file_record(st->ctx, st->device, &(elk_modbus_file_record_t){ .file = LOG_FILE, .record = 1, .count = LOG_RECORDS, .values = zeros });
return error != ELK_OK ? error : elk_modbus_device_add_fifo(st->ctx, st->device, &(elk_modbus_fifo_t){ .address = FIFO_ADDRESS, .count = 0, .values = NULL });
```

```python
dev.add_file_record(EVENT_FILE, 0, [0] * EVENT_RECORDS)   # file number, first record, initial values
dev.add_fifo(ALARM_FIFO, [])                              # pointer address, initial values
```

@ref elk_modbus_device_add_file_record "elk_modbus_device_add_file_record()" adds the file records. Clients read them with FC 14 and write them with FC 15. @ref elk_modbus_device_add_fifo "elk_modbus_device_add_fifo()" adds the queue, which clients read with FC 18. Its `count` and `values` are the initial number of values and their array, here none. Both calls take the same structs as the `file_records` and `fifos` of an @ref elk_modbus_device_options_t "elk_modbus_device_options_t" (and the CANopen call the `canopen_objects` one), so a device described up front and one extended at run time use one form.

The limits are these:

- A file holds records numbered up to 9999, added in ranges of 1 to 126 records that must not overlap. There are at most 16 files and 64 ranges per file.
- A FIFO holds up to 31 values. Storage always has room for all 31, so it can grow later.

CANopen objects for FC 2B/0D work the same way, with @ref elk_modbus_device_add_canopen_object "elk_modbus_device_add_canopen_object()". Each add call has a remove call that takes the same struct and reads only its key: @ref elk_modbus_device_remove_file_record "elk_modbus_device_remove_file_record()" (`file` and `record`: the range that starts there goes, and the file with its last range), @ref elk_modbus_device_remove_fifo "elk_modbus_device_remove_fifo()" (`address`) and @ref elk_modbus_device_remove_canopen_object "elk_modbus_device_remove_canopen_object()" (`node`, `index`, `subindex`). @ref elk_device_remove_function "elk_device_remove_function()" takes a function away by name. What they held stays in the device's arena until the context is destroyed; only the slot is free again. [Step 4 of the tutorial](../tutorial/tutorial-guard.md) fills these from a program.

## Building the device from a config file

The same station can be written as a config file (see [the tutorial](../tutorial/tutorial-start.md)). @ref elk_load_config "elk_load_config()" reads a config and describes the whole of it, its devices, remotes, defined actions and `(endpoint ...)` sections, in an @ref elk_options_t "elk_options_t" (pass NULL to only check the config). It adds nothing to the context it is given: the description lives in that context, and @ref elk_build "elk_build()" makes a context from it, as it does from options written in code. We edit the description first if we like (a port, the web UI, TLS files). Its `source` says what the third argument is: `ELK_CONFIG_FILE` for a path, `ELK_CONFIG_TEXT` for the text of a config already in memory, such as an editor buffer or a string in a test. On failure `elk_last_error(ctx)` says why, starting with `PATH:LINE: ` for the form at fault (`line LINE: ` for text).

Everything a config describes, a program can also build:

- points and behaviours, with @ref elk_device_add_point "elk_device_add_point()";
- faults, with @ref elk_set_fault "elk_set_fault()";
- functions, with @ref elk_device_add_function "elk_device_add_function()";
- what machines and actions do, with hooks and point callbacks ([above](#machines-and-actions-in-code)).

Code-built and loaded devices can be mixed: a program builds a context from the description of a file, then adds a device of its own at run time with @ref elk_add_device "elk_add_device()".

The tutorial program takes `--config FILE`. `main()` reads the file and builds a context from it before it adds the station, so the station is added next to the devices of the file. In the excerpt, `config` is the path from the command line, `options` the endpoint options the program will use (step 2), `loaded` the `elk_options_t` that receives the description and `reader` the context that read it (what `loaded` holds lives in it). The program starts its endpoint itself, so the build only checks the endpoints of the file (`check_only`):

```c
if (elk_create(&reader) != ELK_OK ||
    elk_load_config(reader, ELK_CONFIG_FILE, config, &loaded) != ELK_OK) { ... }
loaded.check_only = true;
if (elk_build(&loaded, &ctx) != ELK_OK) { ... }
elk_list_t devices = { 0 };                 /* no buffer: only counts */
elk_list(ctx, ELK_OBJECT_DEVICE, NULL, &devices);
printf("loaded %s: %zu device(s)\n", config, devices.count);
if (loaded.endpoint_count > 0)
    options = loaded.endpoints[0];   /* the file's (endpoint ...) section as options */
```

In Python \ref elk::core::load_config "load_config()" reads a file and \ref elk::core::Context::build "Context.build()" builds the context from what it returns (`load_config_text()` takes the text of a config); to mix both, put the devices built in code in the `devices` of the returned description before building. When a device needs no code, \ref elk::core::serve "serve()" does it all: it creates a context, loads the config (`config_text` is a string, `config` a path), serves it from a background thread and yields a \ref elk::core::Served "Served" with the context, the endpoint, the port and `device(unit_id)`, and cleans up on exit.

```python
with elk.serve(config_text='(device "device-1" (id (modbus 1)) (point "answer" (id (modbus (holding 0))) (static 7)))', port=0) as srv:
    with Client(srv.port) as plc:
        print("config_text:", plc.holding(0))

with elk.serve(config=str(ROOT / "profiles" / "flow-meter.scm"), port=0) as srv:
    srv.device(1).set_value("flow-rate", 12.5)
    with Client(srv.port) as meter:
        print("flow meter from profiles/flow-meter.scm:", meter.read_f32(4, 0), "m3/h")
```

```text
config_text: [7]
flow meter from profiles/flow-meter.scm: 12.5 m3/h
```

The endpoint is the config's first `(endpoint ...)` section, serving the devices assigned to it; for a config without one, `serve()` gives it an endpoint with the id `"default"` (or the `id` passed) on TCP 1502 and assigns every device to it. Only the keyword arguments you pass override its fields (`elk.serve(config=path, port=0, framing="rtu", idle_timeout_ms=500)`), and `port=0` picks a free loopback port. The host side (`set_value()`, hooks, point callbacks) still works on the devices it loads, so a profile and a few lines of Python often replace a whole model class.

`endpoint_count` is 0 when the file has no `(endpoint ...)` section. Otherwise `endpoints` holds @ref elk_endpoint_t "elk_endpoint_t" entries, so a harness can reuse the transport settings of a profile.

Let's run the self-test with the two-device profile shipped in the repository. The profile already owns units 1 and 2, so we move the station to unit 10:

```bash
./pump_station --self-test --unit 10 --config profiles/two-devices.scm
```

```text
loaded profiles/two-devices.scm: 2 device(s)
device "pump-station", unit 10: 3 holding, 6 input, 1 coil, 3 discrete points
serving 3 device(s) on 127.0.0.1:41347
```

One more call is worth knowing: @ref elk_modbus_device_set_any_unit "elk_modbus_device_set_any_unit()" makes one device answer every unit id nobody else has, like `(any-unit on)`.

## Where next

The device is built, but nothing serves it yet. [Endpoints](library-serve.md) gives it an address and a loop, and [host writes](library-simulate.md) shows how the program moves its values once it is served.

- [Tutorial step 1: Build the device](../tutorial/tutorial-device.md) builds the same station in a config, in C and in Python.
- \ref core.py "Python API reference"
