# Devices and points in Python

Create a context, add the pumping-station device to it and describe its points, strings, ramps and other behaviours, faults, machines, an event log and a FIFO, either in code or from a config file.

## Context and device

A \ref mogbus::core::Context "Context" owns devices and servers; use it as a context manager so
everything is released on exit. \ref mogbus::core::Context::add_device "Context.add_device()" takes a
unit id (the address a client puts in its requests) and a name and returns a
\ref mogbus::core::Device "Device", the handle every later call uses.
\ref mogbus::core::Device::add_point "Device.add_point()" adds points to the device's four tables. The
function `build_station(ctx)` of the example does all of it and returns the device; the code below is
its body. `SETPOINT`, `MODE` and the other capitalised names are the register addresses of
[the station table](../tutorial/tutorial-start.md#the-station):

```python
def build_station(ctx):
    dev = ctx.add_device(1, "Pump station")

    dev.add_point("holding", SETPOINT, "f32", 2.5)                      # level setpoint, m
    dev.add_point("holding", MODE, "u16", AUTO)
    dev.add_point("holding", SITE_NAME, "string", length=8, text="NORTH-01", read_only=True)
    dev.add_point("coil", RUN_COMMAND, "bool", 0)                       # pump run command (manual mode)
    for address in (HIGH_ALARM, LOW_ALARM, RUNNING):
        dev.add_point("discrete", address, "bool", 0)
    dev.add_point("input", LEVEL, "f32", 2.0)                           # tank level, m
    dev.add_point("input", OUTFLOW, "f32", 0.0)                         # m3/h
    dev.add_point("input", CURRENT, "u16", 0)                           # motor current, 0.1 A
    dev.add_point("input", RUN_SECONDS, "u32", 0)                       # pump run seconds
    dev.add_point("input", INFLOW, "f32", word_order="low-first",
                  ramp={"from": 20, "to": 60, "step": 4, "every_ms": 1000, "mode": "bounce"})
    ...
    return dev
```

Each call passes the table, the first address, the type and the start value. Things worth noticing:

- Spaces, types and orders are plain strings (`"holding"`, `"f32"`, `"low-first"`); the enum members
  (\ref mogbus::core::Space "Space", \ref mogbus::core::ValueType "ValueType") work as well, and a
  wrong name raises \ref mogbus::core::MogbusError "MogbusError" listing the valid ones.
- A point owns as many addresses as its type needs: the float32 setpoint is addresses 0 and 1.
  Only configured points exist; an address with no owner stays undefined and a client gets exception
  02 for it.
- Points are created with a start value; `u64` and `s64` start values are floats here, so integers
  above 2^53 round (\ref mogbus::core::Device::read "Device.read()" is always exact).

## A read-only string

The site name is a `string` point: `length` registers of two ASCII characters each, holding or input
table only, starting with `text`. The call is the third line of `build_station`; `read_only=True`
makes every Modbus write that touches the point fail with exception 02, while the host can still
change it with \ref mogbus::core::Device::set_string "Device.set_string()". The [tutorial](../tutorial/tutorial-serve.md) shows a client
trying to write it.

## A ramp

Not everything needs code to move it. The inlet flow is a *ramp*, the last point of `build_station`:
it moves by itself (20, 24, 28 ... 60, then back, one step per second), evaluated when it is read, so
a client sees a live-looking value without any code of yours running. `word_order="low-first"` makes
the float32 send its low register first, the way some legacy meters do; `byte_order="little"` would
swap the bytes of every register as well, and together they give the four classic layouts. A ramp
stops being automatic when something writes it: a client write turns it static, and a host
\ref mogbus::core::Device::set_value "Device.set_value()" makes it host-owned (the [tutorial](../tutorial/tutorial-simulate.md) pins it that
way).

## Sine, lag, noise and degradation

The other behaviours are arguments of `add_point()` too, as the classes \ref mogbus::core::Sine "Sine", \ref mogbus::core::Lag "Lag", \ref mogbus::core::Noise "Noise" and \ref mogbus::core::Degradation "Degradation" (a dict with the same keys works as well). `noise` and `degradation` modify a static, ramp, sine or lag value:

```python
# Outflow in m3/h: 40 plus or minus 6 over a two-minute period, with some gaussian noise.
dev.add_point("input", 2, "f32", sine=mogbus.Sine(40, 6, 120000),
              noise=mogbus.Noise(0.8, every_ms=500, distribution="gaussian"))
# Motor current in tenths of an ampere: follows the "pump running" bit, 63% of the gap every 1.5 s.
dev.add_point("input", 4, "u16", lag=mogbus.Lag(("discrete", 2), 1500, gain=120))
# A sensor that drifts after an hour and fails its reads (exception 04) after six.
dev.add_point("input", 8, "u16", 500,
              degradation=mogbus.Degradation(after_ms=3_600_000, drift_per_hour=6, fail_after_ms=21_600_000))
```

A `Lag` target is a number or `(table, address)` of the point to follow. A point has one of `ramp`, `sine`, `lag` and `clock`. The values mean what the config forms mean ([sine](../config/behaviours/sine.md), [lag](../config/behaviours/lag.md), [noise](../config/behaviours/noise.md), [degradation](../config/behaviours/degradation.md)), and \ref mogbus::core::Device::points "Device.points()" reports them back in `PointInfo`.

## Faults

\ref mogbus::core::Device::set_fault "Device.set_fault()" sets a fault on a device with the options of the config `(fault ...)` form ([reference](../config/faults/index.md)), replacing the fault of that kind, and \ref mogbus::core::Device::clear_fault "Device.clear_fault()" removes it (it raises `MogbusError` when the device has no fault of that kind):

```python
dev.set_fault("exception", code=6, percent=30)              # three answers in ten are "server device busy"
dev.set_fault("delay", delay_ms=800, percent=2)
dev.set_fault("sensor-disconnect", schedule=[(5000, 100)])  # fail 5 s after the start, for 100 requests
dev.clear_fault("exception")
```

It applies from the next request and raises `MogbusError` for what the config loader would reject, and for a fault that a running server of the device cannot honour (`disconnect` on UDP or serial, `mode="checksum"` on Modbus TCP or UDP). A schedule is a list of `(after_ms, count)` steps and excludes `percent`. `Device.info().faults` lists the faults of the device.

### Custom faults

The built-in faults only alter the response. \ref mogbus::core::Device::set_custom_fault "Device.set_custom_fault()" sets a custom fault: a handler of yours that runs before a matching request is processed and may change what the request then reads. \ref mogbus::core::Device::clear_custom_fault "Device.clear_custom_fault()" removes one by name and \ref mogbus::core::Device::custom_faults "Device.custom_faults()" lists them as `CustomFault` objects:

```python
def decouple(dev, target, access, fired):
    if fired:
        dev.write("holding", 1, [777])                       # holding 1 keeps its own value
    else:
        dev.write("holding", 1, dev.read("holding", 0, 1))   # and follows holding 0 again

dev.set_custom_fault("decouple", decouple, target=mogbus.FaultTarget.point("holding", 1), every=4)
dev.custom_faults()                  # [CustomFault(name="decouple", handler=<function decouple>, ...), ...]
dev.clear_custom_fault("decouple")
```

The handler gets the `Device`, the `FaultTarget` (`FaultTarget.device()` or `FaultTarget.point(space, address)`, the first address of a configured point), the `Access` of the matching request (`values` is None) and `fired`. It is called for every matching request, fired or not, so it can undo what it did. It returns None for success, or a `Status` or int (not 0) for a failure; an exception raised by the handler is printed with its traceback and counts as a failure. The request is served normally either way. The handler runs on the thread that steps the server with the context lock held, so it must not block; the lock is reentrant, so it may call the methods of its device (host path: no hook or point action runs). Calling `set_custom_fault()` or `clear_custom_fault()` from a handler raises `MogbusError`.

The options are the trigger (`percent`, or `every` with `fire`, or `schedule`), `function_codes` and `address` filters (an address range needs a device target). A device has at most 4 custom faults; setting a name again replaces it. `MogbusError` is raised for an invalid fault, a point target that is not a point, a full table and an unknown name in `clear_custom_fault()`. See the [C description](../library/library-device.md#custom-faults) for which requests match. A config can describe custom faults with statements instead of a handler: see the [`(fault (kind custom) ...)` form](../config/faults/custom.md).

## Machines and actions in code

A config file has [machines](../config/machines/index.md) and [point actions](../config/actions/index.md) so that it can hold some logic without code. A script already has code, so it gets the same effects with [hooks](python-hooks.md), functions of yours that mogbus calls on a Modbus client request, and with its own loop. A machine and an action run at the moment a request arrives, and so does an access hook:

```python
def before_access(access):
    """Runs before every client request: what an on-read action and a machine of a config would do."""
    if access.kind != mogbus.AccessKind.READ or access.target != mogbus.AccessTarget.TABLE:
        return None
    # (holding 20 (on-read (set! self (+ self 1)))): a counter that grows at every client read.
    if access.space == mogbus.Space.HOLDING and access.address <= 20 < access.address + access.count:
        dev.write("holding", 20, dev.read("holding", 20)[0] + 1)
    # A machine whose on-tick sets the high-level alarm: (set! (discrete 0) (> (input 0) 4)).
    if access.space == mogbus.Space.DISCRETE:
        dev.set_value("discrete", 0, dev.get_value("input", 0) > 4)
    return None  # or an exception code to refuse the request

dev.set_access_hook(before_access)
```

What a config writes in its own language, and what a script uses instead:

| Config | Python |
|---|---|
| [`on-read`](../config/actions/on-read.md) action | access hook with `kind` READ, before the answer is built |
| `set!` of a point in an action (the point stays writable by clients) | \ref mogbus::core::Device::write "Device.write()" |
| [`on-write`](../config/actions/on-write.md) action, machine [`on-write`](../config/machines/on-write.md) | written hook (\ref mogbus::core::Device::set_written_hook "Device.set_written_hook()"), after the write is stored; the access hook can also refuse the write with an exception, which an action cannot |
| action `var` and [`param`](../config/actions/param.md), machine `var` | variables of your script |
| machine states, `on-tick`, `transition` with `when` or `after-ms`, `elapsed-ms` | the access hook (at request time, like a machine) or your own loop; time from `time.monotonic()` |
| `set!` of a point in a machine (the machine owns it: client writes answer exception 02) | \ref mogbus::core::Device::set_value "Device.set_value()" makes the point host-owned the same way |
| machine [state faults](../config/machines/state-fault.md) | `set_fault()` and `clear_fault()` when your state changes |
| [`remote-write`](../config/remote/remote-write.md), [`remote-read`](../config/remote/remote-read.md) | \ref mogbus::core::Context::remote_write "Context.remote_write()", \ref mogbus::core::Context::remote_read "Context.remote_read()" ([remotes](python-remotes.md)); neither blocks, so a hook may call them |
| [`remote-ok?`](../config/remote/remote-ok.md), [`remote-age-ms`](../config/remote/remote-age-ms.md) | \ref mogbus::core::Context::remote "Context.remote()" |
| [`function-code`](../config/device/function-code.md) patterns | `add_function_code()` with a callback |

A hook runs on the thread that serves, with the context locked: keep it short and never block. Like actions, hooks run only for Modbus client requests, so the host writes they make do not call them again. A device loaded from a config file keeps its machines and actions, and a script may add hooks to it as well; `Device.actions` and `set_action_param()` inspect and tune the actions of a loaded config. [Step 3 of the tutorial](../tutorial/tutorial-simulate.md) builds the same pump station with machines in a config and with a hook in C and Python.

## File records and a FIFO

Besides the four tables a device can hold *file records* (clients read them with function code 0x14
and write them with 0x15) and *FIFO queues* (read with 0x18). The elided end of `build_station` adds
an event log of ten records, one register each, in file 1, and an empty alarm queue at pointer
address 100:

```python
dev.add_file_record(EVENT_FILE, 0, [0] * EVENT_RECORDS)
dev.add_fifo(ALARM_FIFO, [])
```

The arguments are the file number, the first record and its initial values for
\ref mogbus::core::Device::add_file_record "Device.add_file_record()", and the pointer address and
the initial values for \ref mogbus::core::Device::add_fifo "Device.add_fifo()". [Hooks](python-hooks.md)
fills and guards them.

## Building the device from a config file

When a device does not need code, describe it as a config file and let \ref mogbus::core::serve "serve()"
do the rest: it creates a context, loads the config, serves it from a background thread and yields a
\ref mogbus::core::Served "Served" with the context, the server, the port and `device(unit_id)`. It
cleans up on exit. `config_text` takes the config as a string, `config` a path. In the example,
`Client` is the small Modbus client of the program, `srv.port` the port the server picked (`port=0`
asks for a free one) and `ROOT` the repository root, so the second call loads the
[`flow-meter` profile](https://github.com/BolvicBolvicovic/mogbus/blob/main/profiles/flow-meter.scm):

```python
with mogbus.serve(config_text='(device (unit-id 1) (holding 0 (static 7)))', port=0) as srv:
    with Client(srv.port) as plc:
        print("config_text:", plc.holding(0))

with mogbus.serve(config=str(ROOT / "profiles" / "flow-meter.scm"), port=0) as srv:
    srv.device(1).set_value("input", 0, 12.5)
    with Client(srv.port) as meter:
        print("flow meter from profiles/flow-meter.scm:", meter.read_f32(4, 0), "m3/h")
```

```text
config_text: [7]
flow meter from profiles/flow-meter.scm: 12.5 m3/h
```

The second block also sets a value from the host on the loaded device, `srv.device(1).set_value(...)`,
the same call as for a device built in code. The server uses what the `mogbus` binary would use: the
config's own `(server ...)` section, or the defaults (TCP on 1502) when it has none. Only the keyword
arguments you pass override its fields (`mogbus.serve(config=path, port=0, mode="rtu-tcp",
idle_timeout_ms=500)`); `port=0` in a network mode picks a free loopback port, and without a config you
get TCP on a free port.

A config is the shortest way to describe a device that needs no code of yours, and the host side
(`set_value()`, hooks) still works on the devices it loads, so a profile and a few lines of Python often
replace a whole model class. To mix both, load a file into
a context you already have with \ref mogbus::core::Context::load_config "Context.load_config()"; its
`(server ...)` section is then available from
\ref mogbus::core::Context::config_server_options "Context.config_server_options()", which [serving](python-serve.md) uses.
\ref mogbus::core::Context::load_config_text "Context.load_config_text()" takes the text of a config
instead of a path.

## See also

- [Devices and points in C](../library/library-device.md)
- [Tutorial step 1: Build the device](../tutorial/tutorial-device.md)
- \ref core.py "Python API reference"
