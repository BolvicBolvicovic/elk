# Hooks in Python

In this chapter we attach callbacks to a station. We react after a client write, refresh a value just before a client reads it, vet client writes with an access hook, log events in file records, answer a vendor function code, and watch or rewrite frames.

## Point callbacks

The real controller does not accept every write, but a Python callback cannot refuse one. The write is applied before the callback runs, and only a device-wide access hook ([below](#the-access-hook)) can end a request, before the point side runs. So the simulated station repairs instead.

\ref elk::core::Device::add_point "Device.add_point()" attaches the callbacks where the point is declared. There are two:

- `on_write=...` runs after a Modbus client write that touches the point was applied. It is the equivalent of pymodbus `setValues`.
- `on_read=...` runs when a client reads the point, before the table value is served, like an `(on-read ...)` action in a config.

Host calls (`set_value()`, `write()`, the control API, the process model) never run them, so a callback may call them without looping.

The example's class `Guards` keeps the device, the `Process` of the [tutorial](../tutorial/tutorial-simulate.md), a list `audit` of the writes it accepted and a counter `repaired`. The setpoint callback puts the last good value back when the client wrote something out of range, or half a float32. The mode callback does the same for a mode that does not exist:

```python
class Guards:
    def __init__(self, dev=None, process=None):
        self.dev = dev
        self.process = process
        self.audit = []             # (function code, space, address, values) of accepted writes
        self.repaired = 0
        self.last_setpoint = 2.5    # put back when a client writes an unusable setpoint
        self.last_mode = AUTO

    def setpoint_written(self, access):
        """The on_write callback of the setpoint: runs after the write was applied."""
        first, last = access.address, access.address + access.count - 1
        setpoint = None
        if first <= SETPOINT and last >= SETPOINT + 1:
            i = SETPOINT - first    # the float32 the client stored, both registers together
            setpoint = struct.unpack(">f", struct.pack(">HH", access.values[i],
                                                       access.values[i + 1]))[0]
        if setpoint is not None and SETPOINT_RANGE[0] <= setpoint <= SETPOINT_RANGE[1]:
            self.last_setpoint = setpoint
            self.audit.append((access.function_code, access.space.name.lower(),
                               access.address, list(access.values)))
            if self.process is not None:
                self.process.event(EV_SETPOINT)
            return
        self.repaired += 1
        self.dev.write("holding", SETPOINT,
                       list(struct.unpack(">HH", struct.pack(">f", self.last_setpoint))))
```

> **Tip:** When the rule is only "stay between two numbers", you do not need a callback to enforce it.
> Give the point a range (`range=(0.5, 4.5)` in `add_point()`): a Modbus write outside it is refused
> with exception 03 before any callback runs, and nothing of the request is stored. The repair below is
> the pattern for a rule that a range cannot say, and it keeps the callback useful for the audit log.

The callbacks are attached with the points. They only run once an endpoint serves the device:

```python
dev.add_point("holding", SETPOINT, "f32", 2.5, on_write=guards.setpoint_written)
dev.add_point("holding", MODE, "u16", AUTO, on_write=guards.mode_written)
```

A point that was created elsewhere, such as in a config file or by a machine, gets its callbacks afterwards. We use \ref elk::core::Device::point_on_read "Device.point_on_read()" and \ref elk::core::Device::point_on_write "Device.point_on_write()", named like the C \ref elk_set_hook "elk_set_hook()". They take the point's table and first address, set or replace a callback, and `None` removes one:

```python
dev.point_on_write("mode", guards.mode_written)   # a config-loaded point
dev.point_on_read("current", None)                  # remove it again
```

The callback receives an \ref elk::core::Access "Access". It holds:

- the kind (`AccessKind.WRITE`), and `values`, the registers that were stored, starting at `access.address` (None on a read);
- the table, the first address, the count and the function code.

A write of several registers can cover the setpoint without starting there, which is why the callback computes `SETPOINT - first`.

Now a client (`plc`, the example's `Client`) writes an out-of-range setpoint, then a valid one, then switches to manual mode and writes the run command:

```python
plc.write_f32(SETPOINT, 9.0)              # a write is never refused: the callback repairs it
print("setpoint after:", plc.read_f32(3, SETPOINT))
plc.write_f32(SETPOINT, 3.0)
plc.write("holding", MODE, "u16", MANUAL)
plc.write("coil", RUN_COMMAND, "bool", False)
print("audit:", guards.audit)
```

```text
setpoint after: 2.5
audit: [(16, 'holding', 0, [16448, 0]), (6, 'holding', 2, [2]), (5, 'coil', 0, [0])]
```

`16448, 0` is 3.0 as a float32 (`0x4040 0x0000`). The repaired writes are not in the audit trail, because the callback only records what it let stand. Writing to the site name never reaches a callback: the point is `read_only`, so the request fails with exception 02 first.

An `on_read` callback refreshes a value at request time. The example computes the motor current when a client asks for it, instead of publishing it on every tick of the process:

```python
def current_read(self, access):
    """The on_read callback of the motor current: computed from the pump at request time."""
    current = round(10 * (10 + 2 * self.dev.get_value("level"))) if self.process.pump else 0
    self.dev.set_value("current", current)

dev.add_point("input", CURRENT, "u16", 0, on_read=guards.current_read)
```

The served value is read after every callback and action ran, so the client sees what the callback stored. An exception in a callback is printed with its traceback and swallowed. The read still returns the stored value, and the write stays applied.

> **Note:** The callback runs on the endpoint thread with the context lock held. The lock is reentrant, so
> the callback can call the methods of its own device (the example's callbacks append to the event log),
> but it must stay short. See [threads and locks](../library/library-lifetimes.md#threads-in-python).

## Where a callback runs

- Reads (FC 01, 02, 03, 04, the read half of FC 0x17 (decimal 23, Read/Write Multiple Registers) and the `registers` action of [user-defined function codes](../modbus/user-defined-function-codes.md)): after the range is known to be defined and before the table is read.
- Writes (FC 05, 06, 0F, 10, 16 and the write half of FC 0x17): after the write was applied, before the response is sent. FC 0x17 runs the write side first, `on_write` of the written range, and then the read side. So what `on_write` repaired is what the read half serves.
- A request that spans several points runs each point's callback once, in address order: first the point's callback, then its `(on-read ...)` or `(on-write ...)` [actions](../config/actions/index.md). A device-wide access hook ([below](#the-access-hook)) may have ended the request before the point side ran. From there on, only a failing action answers exception 04, after it ran.
- An undefined address, a read-only point or a machine-driven point answers exception 02 without calling anything. A request answered with an exception never runs `on_write`.
- Host calls never run callbacks. Built-in faults only alter the response, so `on_write` also runs when the response is then dropped, delayed or corrupted.
- File records (FC 14, 15), FIFO queues (FC 18) and CANopen objects (FC 2B/0D) have no callbacks.

The rules per function code are in [Hooks in C](../library/library-hooks.md#per-point-callbacks).

## The access hook

The real controller does not accept every write. A *device-wide access hook* gives the simulated one the same manners. \ref elk::core::Device::set_access_hook "Device.set_access_hook()" installs a callable that runs on every Modbus client request to the device (never on host calls). It either lets the request through or answers an exception.

It runs before the point side. A refused request never reaches a point's `on_read` or `on_write` callback or its actions, and a refused write is never applied.

The tutorial example repairs instead of refusing (above). A program that refuses keeps its rules in a class like the one below. It keeps the device, the `Process` of the [tutorial](../tutorial/tutorial-simulate.md), a list `audit` of the writes it accepted and a counter `refused`. It refuses setpoints outside 0.5 to 4.5 m, half a float32 and modes above 2:

```python
class Policy:
    def __call__(self, access):
        if access.kind != elk.AccessKind.WRITE or access.target != elk.AccessTarget.TABLE:
            return None
        values = access.values
        first, last = access.address, access.address + access.count - 1
        if access.space == elk.Space.HOLDING:
            if first <= SETPOINT + 1 and last >= SETPOINT:
                # The setpoint is a float32 in two registers: both must be written together.
                if first > SETPOINT or last < SETPOINT + 1:
                    return self.refuse(access)
                i = SETPOINT - first
                setpoint = struct.unpack(">f", struct.pack(">HH", values[i], values[i + 1]))[0]
                if not SETPOINT_RANGE[0] <= setpoint <= SETPOINT_RANGE[1]:
                    return self.refuse(access)
            if first <= MODE <= last and values[MODE - first] > MANUAL:
                return self.refuse(access)
        self.audit.append((access.function_code, access.space.name.lower(), access.address, list(values)))
        return None

    def refuse(self, access):
        self.refused += 1
        return 3                    # illegal data value
```

We install it on the device with:

```python
policy = Policy(dev, process)
dev.set_access_hook(policy)
```

The hook receives an \ref elk::core::Access "Access" with the kind (read or write), the target, the table, the first address, the count, the raw values about to be written, the function code and the `protocol`. The protocol is `AccessProtocol.MODBUS` for a Modbus request, and `AccessProtocol.MQTT` for an MQTT client writing a point of a device that an MQTT broker serves: a write of the `TABLE` target with function code 0, whose table and address are the point's Modbus mapping (`Space.NONE` and 0 for a point without one) and whose values are what a Modbus write of the same value would store. A hook for Modbus only checks `access.protocol` first.

Returning `None` lets the request go on. Returning a code from 1 to 255 answers that Modbus exception, and the write changes nothing.

The same hook is called for file records, FIFO queues and CANopen objects, which is why it checks `access.target` first. Reads reach it too, so a hook may refresh a value just before it is read. After it lets a read through, the points' `on_read` callbacks and `(on-read ...)` actions still run before the value is served.

Here, `values[i]` and `values[i + 1]` are the two registers of the float32 the client is writing, which the hook decodes with `struct`.

Now a client (`plc`, a `Client`) misbehaves. It writes an out-of-range setpoint, then a valid one, then switches to manual mode and writes the run command:

```python
try:
    plc.write_f32(SETPOINT, 9.0)
except ModbusException as exc:
    print("setpoint 9.0 m:", exc)
plc.write_f32(SETPOINT, 3.0)
print("setpoint now:", plc.read_f32(3, SETPOINT))
plc.write("holding", MODE, "u16", MANUAL)
plc.write("coil", RUN_COMMAND, "bool", False)
print("audit:", policy.audit)
```

```text
setpoint 9.0 m: function 0x10 failed with exception 03
setpoint now: 3.0
audit: [(16, 'holding', 0, [16448, 0]), (6, 'holding', 2, [2]), (5, 'coil', 0, [0])]
```

`16448, 0` is 3.0 as a float32 (`0x4040 0x0000`). The refused writes are not in the audit trail, because the hook only records what it let through. Writing to the site name never reaches the hook: the point is `read_only`, so the request fails with exception 02 first.

> **Note:** The hook runs on the endpoint thread with the context lock held. The lock is reentrant, so
> the hook can call the methods of its own device (this hook appends to the event log), but
> it must stay short. See [threads and locks](../library/library-lifetimes.md#threads-in-python).

## Reacting after a write

The access hook runs before the write, so it is the wrong place to record that something changed: a later hook, or the write itself, may still refuse it.

\ref elk::core::Device::set_written_hook "Device.set_written_hook()" installs a callable that runs after a client write was applied. It is the equivalent of pymodbus `setValues`, like the per-point `on_write` callback above, but it is one callable for the whole device, table points and file records, instead of one per point.

It runs once per written range, with the same `Access`, and `values` holds what was stored. It does not run for refused writes or for host calls such as `set_value()`, so it may call them without looping.

A method of the same class logs the setpoint change in the event log (`self.process.event(...)` appends an event, see the [tutorial](../tutorial/tutorial-simulate.md)):

```python
def written(self, access):
    if (access.target == elk.AccessTarget.TABLE and
            access.space == elk.Space.HOLDING and
            access.address <= SETPOINT < access.address + access.count and
            self.process is not None):
        self.process.event(EV_SETPOINT)

dev.set_written_hook(policy.written)
```

An exception in the hook is printed and swallowed, and the write stays applied. Faults do not change this: the hook also runs when the response is then dropped.

## A vendor function code

A device can also answer function codes the standard does not define, such as the vendor codes of commercial PLCs. \ref elk::core::Device::add_function "Device.add_function(name, callback, modbus=CODE)" declares one with a Python callback that gets the call and returns the reply.

The station answers 0x41 (`FC_STATUS_BLOCK`), "read station status block", with a block computed from the live values when the request arrives. In the example, `add_status_block(dev, process, guards)` defines it, and `status` is the callback. The reply carries the block id, the mode, the alarm and pump flags, the level in cm, the outflow in 0.1 m3/h and the repaired-write count:

```python
def status(call):
    if call.modbus.data != b"\x01":
        return 3                                  # an int is a Modbus exception code
    flags = process.high | (process.low << 1) | (process.pump << 2)
    return struct.pack(">BBBHHH", 1, int(dev.get_value("mode")), flags,
                       round(dev.get_value("level") * 100),
                       round(dev.get_value("outflow") * 10), guards.repaired)

dev.add_function("status-block", status, modbus=FC_STATUS_BLOCK)
```

The callback returns one of three things:

- bytes: the reply data, at most 252;
- an int: an exception code;
- None: no response.

An exception raised inside it is printed and answered with exception 04. Like the point callbacks, it runs on the endpoint thread with the lock held, so it may read the device.

The client side is one call, `call(pdu)`. It sends a raw request (the function code and its data) and returns the reply:

```python
block = plc.call(struct.pack(">BB", FC_STATUS_BLOCK, 1))
```

The request goes through the same path as any other: faults, listen-only, counters and metrics apply. See [functions](../modbus/user-defined-function-codes.md#programmable-from-c-and-python) for the rules.

## Watching and rewriting frames

\ref elk::core::Endpoint::set_frame_hook "Endpoint.set_frame_hook()" shows every frame an endpoint receives and sends (the counterpart of pymodbus `trace_packet`). It also lets a test rewrite or drop frames, which fixed faults cannot do.

The hook gets a `Frame` (`direction`, `link`, `framing`, `peer`, `data`, `capacity`). It returns `None` to pass the frame on, the replacement bytes, or `b""` to drop it.

This example is not part of the tutorial program: `endpoint` is the started endpoint and `log` is a list. The hook records every frame and breaks the last byte of every answer:

```python
def hook(frame):
    log.append((frame.direction.name, frame.data.hex()))
    if frame.direction == elk.FrameDirection.SENT:
        return frame.data[:-1] + bytes([frame.data[-1] ^ 0xFF])   # the client sees a wrong last byte

endpoint.set_frame_hook(hook)
```

Received frames are shown before they are validated, so the rewritten bytes are handled as if they had arrived. Sent frames are shown after fault injection and just before they are written.

A replacement longer than `capacity` drops the frame and logs a warning. An exception in the hook is printed and lets the frame through. The same rules per transport are in [frame hooks in C](../library/library-hooks.md#watching-and-rewriting-frames).

To read a frame, we use \ref elk::core::decode_frame "decode_frame()". It decodes bytes (or hex text, or the ASCII text starting with `:`) into readable text, or with `as_dict=True` into a dict of the same fields: `elk.decode_frame(frame.data)`. A damaged frame is not an error: its fields are there, `ok` is false and `errors` lists the problems. See [Decoding frames](../modbus/decoding-frames.md).

## Watching connections

\ref elk::core::Endpoint::set_connection_hook "Endpoint.set_connection_hook()" tells us when a client connects to or leaves an endpoint (the counterpart of pymodbus `trace_connect`).

The hook gets a `Connection` (`connected`, `id`, `link`, `peer`, `reason`). `id` is the same in the open and the close event. `reason` is a `CloseReason`: `NONE` for an open event, then `PEER`, `IDLE_TIMEOUT`, `DISCONNECT_FAULT`, `TLS`, `ENDPOINT_STOP` or `ERROR`:

```python
endpoint.set_connection_hook(lambda c: print(c.id, c.peer, "open" if c.connected else c.reason.name))
```

It fires for the `tcp`, `rtu-tcp` and `ascii-tcp` modes. On the other modes it is accepted and never called. Every announced connection gets exactly one close event, also when the endpoint is closed with clients connected. The rules are in [connection hooks in C](../library/library-hooks.md#watching-connections).

## Where next

Hooks let your code decide what a client sees. The C chapter shows the same hooks, the tutorial step uses them to guard the station, and the Modbus pages say what a hook can and cannot change on the wire.

- [Hooks in C](../library/library-hooks.md)
- [Tutorial step 4: Guard clients and keep records](../tutorial/tutorial-guard.md)
- [Writes are all-or-nothing](../modbus/writes.md)
- [File record reads (0x14)](../modbus/fc14-read-file-record.md) and [FIFO reads (0x18)](../modbus/fc18-read-fifo-queue.md)
- \ref core.py "Python API reference"
