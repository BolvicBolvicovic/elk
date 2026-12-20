# Hooks in C and Python

In this chapter we hook our own code into the library. We refresh a value just before a client reads it, vet client writes, react after accepted writes, log events in file records, answer a vendor function code, and watch or rewrite frames.

## Per-point callbacks

A *point callback* (@ref elk_hook_fn "elk_hook_fn" on a point, set with @ref elk_set_hook "elk_set_hook()") runs on the Modbus client path of one point. It is the embedded counterpart of subclassing a datastore. There are two kinds:

- `on_read` runs when a Modbus client reads the point, before the table value is served. The client receives what the callback stored, like an `(on-read ...)` [action](../config/actions/on-read.md) of a config.
- `on_write` runs after a client write that touches the point was applied, and before the response is sent. It is the counterpart of pymodbus `setValues`: the host can react to a write (a mode change, a command register) instead of polling for it.

The callback gets the `user` pointer, the device, the point name and an @ref elk_access_t "elk_access_t" that describes the request:

- `kind` is `ELK_ACCESS_READ` before the table value is served, or `ELK_ACCESS_WRITE` after the write was applied. For a write, `payload.table.values` holds the registers that were stored (bits as 0 or 1). For a read it is NULL.
- `payload.table.space`, the first `payload.table.address`, the `payload.table.count` and the `function_code` describe the request range. `target` is always `ELK_TARGET_TABLE`.

The range may extend past the point. A write of ten registers around the point calls the callback once, for the point.

We declare a callback with the point, in the @ref elk_point_t "elk_point_t" fields `on_read` and `on_write` and their `user` pointers `on_read_user` and `on_write_user`. We can also set or replace it later with @ref elk_set_hook "elk_set_hook()", phase `ELK_HOOK_BEFORE_READ` for `on_read` and `ELK_HOOK_AFTER_WRITE` for `on_write`; a NULL `fn` removes it. A point callback returns 0; the value is ignored. A callback is not part of a config, and it does not survive @ref elk_destroy "elk_destroy()".

In the tutorial program, `main()` installs its functions on the station's points. It passes the address of its `struct station` (see [step 1](../tutorial/tutorial-device.md)) as the `user` pointer, which the library hands back on every call:

```c
const elk_hook_t hooks[] = {
	{ .device = st.device, .point = "current",     .phase = ELK_HOOK_BEFORE_READ, .fn = on_current_read,   .user = &st },
	{ .device = st.device, .point = "setpoint",    .phase = ELK_HOOK_AFTER_WRITE, .fn = on_setpoint_write, .user = &st },
	{ .device = st.device, .point = "mode",        .phase = ELK_HOOK_AFTER_WRITE, .fn = on_mode_write,     .user = &st },
	{ .device = st.device, .point = "run-command", .phase = ELK_HOOK_AFTER_WRITE, .fn = on_run_write,      .user = &st },
};
for (size_t i = 0; i < sizeof(hooks) / sizeof(hooks[0]); i++)
	elk_set_hook(st.ctx, &hooks[i]);
```

Each point has its own callback, so the program does not switch on addresses inside one function.

The real controller does not accept every setpoint, but a callback cannot refuse a write. The write is applied before the callback runs, and only a device-wide access hook ([below](#the-device-wide-access-hook)) can end a request, before the point side runs. So the station repairs instead. The on-write callback of the setpoint puts the last good value back when the client wrote something out of range. It also logs the accepted changes in the event log, instead of polling the register every tick:

```c
static uint8_t
on_setpoint_write(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	struct station*	st = user;
	uint32_t	end = a->payload.table.address + a->payload.table.count;
	uint16_t	regs[2];

	if (a->payload.table.address <= HOLD_SETPOINT && end > HOLD_SETPOINT + 1)
	{
		double	sp = float_of(a->payload.table.values + (HOLD_SETPOINT - a->payload.table.address));

		if (sp >= 0.5 && sp <= 4.5)
		{
			st->setpoint = sp;
			st->accepted++;
			log_event(st, EVT_SETPOINT | (uint16_t)(sp * 10));
			return 0;
		}
	}
	st->repaired++;
	regs_of(st->setpoint, regs);
	elk_modbus_device_write_registers(ctx, device, ELK_MODBUS_HOLDING, HOLD_SETPOINT, 2, regs);	/* put the good value back */
	return 0;
}
```

```python
class Guards:
    def setpoint_written(self, access):
        """The on_write callback of the setpoint: runs after the write was applied."""
        first, last = access.address, access.address + access.count - 1
        setpoint = None
        if first <= SETPOINT and last >= SETPOINT + 1:
            i = SETPOINT - first    # the float32 the client stored, both registers together
            setpoint = struct.unpack(">f", struct.pack(">HH", access.values[i], access.values[i + 1]))[0]
        if setpoint is not None and SETPOINT_RANGE[0] <= setpoint <= SETPOINT_RANGE[1]:
            self.last_setpoint = setpoint
            self.audit.append((access.function_code, access.space.name.lower(),
                               access.address, list(access.values)))
            return
        self.repaired += 1
        self.dev.write("holding", SETPOINT,
                       list(struct.unpack(">HH", struct.pack(">f", self.last_setpoint))))

    def current_read(self, access):
        """The on_read callback of the motor current: computed from the pump at request time."""
        current = round(10 * (10 + 2 * self.dev.get_value("level"))) if self.process.pump else 0
        self.dev.set_value("current", current)

dev.add_point("holding", SETPOINT, "f32", 2.5, on_write=guards.setpoint_written)
dev.add_point("input", CURRENT, "u16", 0, on_read=guards.current_read)
dev.point_on_write("mode", guards.mode_written)   # a point created elsewhere (a config, a machine)
dev.point_on_read("current", None)                  # None removes a callback again
```

In Python a callback cannot refuse a write either: it is applied before the callback runs, and only the access hook below can end a request, so the simulated station repairs instead. \ref elk::core::Device::add_point "Device.add_point()" attaches `on_write=...` (after a Modbus client write that touches the point was applied, the equivalent of pymodbus `setValues`) and `on_read=...` (before the table value is served); \ref elk::core::Device::point_on_read "Device.point_on_read()" and \ref elk::core::Device::point_on_write "Device.point_on_write()" do the same for a point that exists already, taking the point name. The callback receives an \ref elk::core::Access "Access" with the kind, `values` (the registers that were stored, starting at `access.address`; None on a read), the table, the first address, the count and the function code. A write of several registers can cover the setpoint without starting there, which is why the callback computes `SETPOINT - first`. An exception in a callback is printed with its traceback and swallowed; the read still returns the stored value and the write stays applied. The callback runs on the endpoint thread with the context lock held; the lock is reentrant, so it may call the methods of its own device, but it must stay short (see [threads and locks](library-lifetimes.md#threads-in-python)).

> **Tip:** When the rule is only "stay between two numbers", you do not need a callback to enforce it. Give the point a range (`range=(0.5, 4.5)` in `add_point()`): a Modbus write outside it is refused with exception 03 before any callback runs, and nothing of the request is stored. The repair above is the pattern for a rule that a range cannot say, and it keeps the callback useful for the audit log.

With a client `plc` that writes an out-of-range setpoint, a valid one, switches to manual mode and writes the run command:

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

> **Tip:** When the rule is only "stay between two numbers", you do not need a callback to enforce it. Give the point a `range` (`.type = ELK_TYPE_F32, .ranged = true` and `.range.as_f32 = { .min = 0.5, .max = 4.5, .start = 2.5 }`): a Modbus write outside it is refused with exception 03 before any callback runs, and nothing of the request is stored. The repair below is the pattern for a rule that a range cannot say, and it keeps the callback useful for the audit log.

The on-read callback of the motor current refreshes the value at request time. The client always reads the current of the running pump, however slow the host loop is:

```c
static uint8_t
on_current_read(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	struct station*	st = user;

	(void)a;
	elk_device_write(ctx, device, "current", &ELK_U16(st->pump ? 85 : 0), ELK_WRITE_HOST_OWNED);
	return 0;
}
```

In the self-test, an out-of-range setpoint is put back and an accepted one advances the event counter:

```text
  ok   FC 16 setpoint 9.0 m is accepted: nothing refuses a write
  ok   the on-write callback put the last good setpoint back
  ok   the repaired write logged no setpoint event
  ok   the on-write callback logged the setpoint event
```

## Where a callback runs

- Reads (FC 01, 02, 03, 04, the read half of FC 0x17 (decimal 23, Read/Write Multiple Registers) and the `registers` action of [user-defined function codes](../modbus/user-defined-function-codes.md)): after the range is known to be defined and before the table is read, so the client receives what the callback stored.
- Writes (FC 05, 06, 0F, 10, 16 and the write half of FC 0x17): after the write was applied, before the response is sent. FC 16 reports the masked result that was stored. FC 0x17 runs the write side first, `on_write` of the written range, and then the read side. So what `on_write` repaired is what the read half serves.
- The callback runs next to the point's config actions, in address order. For every point the request touches, first its callback runs, then its `(on-read ...)` or `(on-write ...)` [actions](../config/actions/index.md). A request that spans several points walks them in address order.
- An undefined address, a read-only point or a machine-driven point answers exception 02 without calling anything. That is why the example's read-only site name needs no callback.
- A callback cannot end the request or answer an exception. A device-wide access hook ([below](#the-device-wide-access-hook)) may veto the whole request before the point side runs, and only a failing config action still fails the request, with exception 04 after it ran. The write stays applied whatever the callback does, which is why the example repairs a bad value with a host write. That write is itself a host call, so it runs no callback.
- Host calls never run callbacks. `elk_modbus_device_read_registers()`, `elk_modbus_device_write_registers()`, `elk_device_write()`, `elk_device_read()`, the HTTP control API and machines see the stored values, so a callback may call them without triggering itself. A request answered with an exception never runs `on_write`.
- Built-in faults only alter the response. So `on_write` also runs when the response is then dropped, delayed or corrupted, and a `restart` fault resets the device after the response is built, when the callback has already run. With `broadcast-execute` on, the callback runs once per device.
- File records (FC 14, 15), FIFO queues (FC 18) and CANopen objects (FC 2B/0D) have no callbacks. The host fills and reads them with `elk_device_*` calls.

The callback runs on the thread that steps the endpoint. It may call the other `elk_device_*` functions on the same device (the example calls `elk_device_write()`, `elk_modbus_device_write_registers()` and the file-record writes), but it must not block, because no other client is served meanwhile. The pointers in the access are valid only during the call.

## The device-wide access hook

A *device-wide access hook* (an @ref elk_hook_fn "elk_hook_fn" with no point) runs on the Modbus client path of one device, before the point side of the request. It is the other half of subclassing a datastore. A point callback sees one point after the fact. The access hook sees every request to the device before it is served, and it may veto it.

We install it with @ref elk_set_hook "elk_set_hook()", once for `ELK_HOOK_BEFORE_READ` and once for `ELK_HOOK_BEFORE_WRITE` (the same function can serve both). A NULL `fn` removes it, and a device has one hook per phase, so a new one replaces the old. Its return value is 0, or the exception code that vetoes the request.

The tutorial program corrects bad writes instead of refusing them (above). A program that refuses them installs a hook like this one:

```c
static uint8_t
on_access(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	if (a->kind == ELK_ACCESS_WRITE && a->payload.table.space == ELK_MODBUS_HOLDING
	    && a->payload.table.address <= HOLD_MODE && a->payload.table.address + a->payload.table.count > HOLD_MODE
	    && a->payload.table.values[HOLD_MODE - a->payload.table.address] > 2)
		return 3; /* exception 03, illegal data value: the write is not made */
	return 0;
}

elk_set_hook(st.ctx, &(elk_hook_t){ .device = st.device, .phase = ELK_HOOK_BEFORE_READ,  .fn = on_access, .user = &st });
elk_set_hook(st.ctx, &(elk_hook_t){ .device = st.device, .phase = ELK_HOOK_BEFORE_WRITE, .fn = on_access, .user = &st });
```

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

policy = Policy(dev, process)
dev.set_access_hook(policy)
```

In Python \ref elk::core::Device::set_access_hook "Device.set_access_hook()" installs a callable that runs on every Modbus client request to the device (never on host calls) before the point side; it returns `None` to let the request go on, or a code from 1 to 255 to answer that Modbus exception, and the write changes nothing. The \ref elk::core::Access "Access" it receives holds the kind, the target, the table, the first address, the count, the raw values about to be written, the function code and the `protocol`: `AccessProtocol.MODBUS`, or `AccessProtocol.MQTT` for an MQTT client writing a point of a device that a broker serves (a write of the `TABLE` target with function code 0, whose table and address are the point's Modbus mapping, `Space.NONE` and 0 for a point without one). The same hook is called for file records, FIFO queues and CANopen objects, which is why it checks `access.target` first, and for reads, so a hook may refresh a value just before it is read. With a client that writes an out-of-range setpoint:

```python
try:
    plc.write_f32(SETPOINT, 9.0)
except ModbusException as exc:
    print("setpoint 9.0 m:", exc)
plc.write_f32(SETPOINT, 3.0)
print("setpoint now:", plc.read_f32(3, SETPOINT))
```

```text
setpoint 9.0 m: function 0x10 failed with exception 03
setpoint now: 3.0
```

The hook gets the `user` pointer, the device, a NULL point name and an @ref elk_access_t "elk_access_t" that describes the request: `kind` (read or write), the `target`, the `function_code` and the fields the target uses. `target` tags the union `payload`: read only the member it names. For the four tables that is `payload.table`: `space`, the first `address`, the `count` of registers or bits and, for writes, the raw `values` about to be stored (bits as 0 or 1; NULL for reads).

`protocol` says who is accessing. A Modbus request is `ELK_PROTOCOL_MODBUS`, and the hooks of a device and of its points also see an MQTT client writing a point of a device that an MQTT broker endpoint serves, as `ELK_PROTOCOL_MQTT`: a write, with `function_code` 0 and the `ELK_TARGET_TABLE` of the point, whose `values` are what a Modbus write of the same value would store. A point without a Modbus mapping has `space` `ELK_MODBUS_SPACE_COUNT` and `address` 0 there (its own on-write callback never runs, it needs a Modbus mapping). A hook that handles only Modbus checks `protocol` first. A veto, whatever its code, refuses the write: MQTT 3.1.1 cannot say so to the client, which is acknowledged as usual.

We return 0 to let the request go on, or a Modbus exception code to answer instead. A vetoed write changes nothing, so [writes stay all-or-nothing](../modbus/writes.md).

The hook runs first, then the point side:

- A vetoed request never reaches the points. No `on_read` or `on_write` callback and no `(on-read ...)` or `(on-write ...)` action runs. A vetoed write is never applied, so it is never reported to an `on_write` callback either.
- A request the hook lets through continues to the point side described above. On a read, the points' `on_read` callbacks and `(on-read ...)` actions run before the value is served. On a write, the write is applied, and then the points' `on_write` callbacks and `(on-write ...)` actions run.
- A hook cannot act *after* a write. For that, we use the post-write hook below or the per-point `on_write` callback above.

## Where the access hook runs

- Reads (FC 01, 02, 03, 04, the read half of FC 17 and the `registers` action of [user-defined function codes](../modbus/user-defined-function-codes.md)): after the range is known to be defined and before the table is read, so the client receives what the hook stored.
- Writes (FC 05, 06, 0F, 10, 16 and the write half of FC 17): after the range is known to be defined and writable, before anything is stored. FC 16 reports the masked result that would be stored. FC 17 runs the write hook first, then (once the write is applied) the read hook. An exception from the read hook leaves the write applied.
- An undefined address, a read-only point or a machine-driven point answers exception 02 without calling the hook.
- The exception counts like any other the simulator answers (diagnostic counter, metrics). With `broadcast-execute` on, the hook runs once per device, and faults still act on the response.
- Diagnostics (FC 08) and device identification (FC 2B/0E) are not covered.

The hook runs on the thread that steps the endpoint. It may call the other `elk_device_*` functions on the same device (for example `elk_device_read()` and `set_fifo`), but it must not block, because no other client is served meanwhile. The pointers in the access are valid only during the call. A hook is not part of a config, and it does not survive @ref elk_destroy "elk_destroy()".

## Reacting after a write

The access hook runs before a write, so it cannot tell that the write happened. For that we have the *post-write hook*, an @ref elk_hook_fn "elk_hook_fn" with no point installed for `ELK_HOOK_AFTER_WRITE` with @ref elk_set_hook "elk_set_hook()" (its return value is ignored). It runs after a Modbus client write was applied. It is the embedded counterpart of pymodbus `setValues`, like the per-point `on_write` callback above, but it is one function for the whole device, table points and file records included, instead of one per point.

The tutorial program logs accepted writes in its on-write callbacks. A program that keeps one log for the whole device installs a written hook like this:

```c
static uint8_t
on_written(void* user, elk_t* ctx, const char* device, const char* point, const elk_access_t* a)
{
	struct station* st = user;
	uint32_t end = a->payload.table.address + a->payload.table.count;

	if (a->payload.table.address <= HOLD_MODE && end > HOLD_MODE)
		log_event(st, EVT_MODE | a->payload.table.values[HOLD_MODE - a->payload.table.address]);
	return 0;
}

elk_set_hook(st.ctx, &(elk_hook_t){ .device = st.device, .phase = ELK_HOOK_AFTER_WRITE, .fn = on_written, .user = &st });
```

```python
def written(self, access):
    if (access.target == elk.AccessTarget.TABLE and
            access.space == elk.Space.HOLDING and
            access.address <= SETPOINT < access.address + access.count and
            self.process is not None):
        self.process.event(EV_SETPOINT)

dev.set_written_hook(policy.written)
```

In Python \ref elk::core::Device::set_written_hook "Device.set_written_hook()" is the equivalent of pymodbus `setValues` for the whole device, table points and file records: it runs once per written range with the same `Access`, `values` holds what was stored, and it does not run for refused writes or for host calls such as `set_value()`. An exception in the hook is printed and swallowed, and the write stays applied.

In the excerpt, `a` is the access describing the write that was applied, and `end` is the first address after the written range. The program writes a line to its event log when the range covers the mode register.

The hook gets the same @ref elk_access_t "elk_access_t" as the access hook, with `kind` always `ELK_ACCESS_WRITE` and `payload.table.values` the registers that were stored (bits as 0 or 1; for FC 16 the masked result). It runs once per written range: for FC 05, 06, 0F, 10, 16, the write half of FC 17 (before the read half is answered) and, once per sub-request in order, FC 15 file records (`ELK_TARGET_FILE_RECORD`). With `broadcast-execute` on, it runs once per device.

- It does not run for a write the access hook vetoed, for a request answered with an exception, or for host calls (`elk_modbus_device_write_registers`, `elk_device_write`, the HTTP control API, machines). That is why `log_event` and the other `elk_device_*` calls it makes do not trigger it again.
- Built-in faults only alter the response. So the hook runs even when the response is then dropped, delayed or corrupted, and a `restart` fault resets the device after the response is built, when the hook has already run.
- There is one hook per device, a new one replaces it and NULL removes it. It runs on the endpoint thread, it must not block, and the `values` pointer is valid only during the call.

For a single table point, the per-point `on_write` callback above does the same next to the point's `(on-write ...)` actions. The written hook covers every write to the device, file records included, in one function. It runs even when the write spans several points.

## Targets of the access hook

`target` is `ELK_TARGET_TABLE` (0) unless the request reaches another store, and `payload` holds only the member of that target. Code that handles only tables must check it, because the other targets reach hooks too.

| `target` | Function codes | Member of `payload` and its fields |
|---|---|---|
| `ELK_TARGET_TABLE` | 01-06, 0F, 10, 16, 17, user-defined `registers` | `table`: `space`, `address`, `count`, `values` (writes) |
| `ELK_TARGET_FILE_RECORD` | 14, 15 | `file_record`: `file`, `record` (first record), `count` (records), `values` (writes) |
| `ELK_TARGET_FIFO` | 18 | `fifo`: `address` (the queue's pointer address), reads only |
| `ELK_TARGET_CANOPEN` | 2B/0D | `canopen`: `node`, `index`, `subindex`, `offset` (byte offset), `count` (bytes), `data`/`data_size` (writes) |

Each target has its own moment:

- FC 14 (Read File Record): after the whole request is validated, the read hook runs once per sub-request in request order, and then the response is built. So records the hook rewrote are what the client reads. A nonzero return answers that exception, and later sub-requests are not offered to the hook.
- FC 15 (Write File Record): after validation, the write hook runs for every sub-request in order before anything is written. A nonzero return writes nothing.
- FC 18 (Read FIFO Queue): after the address is known to exist and before the queue is read.
- FC 2B/0D (CANopen): once the object exists and the range is inside it. A veto is answered as the extended failure `CE` with the SDO abort code `0x08000020`, whatever nonzero value is returned, because the CANopen response has no place for a Modbus exception code (see [CANopen General Reference](../modbus/fc2b-0d-canopen-general-reference.md)).

## A vendor function code

Some devices answer function codes the standard does not define. The pump station answers the vendor code 0x41, "read station status block", with a block computed from the live values at request time.

@ref elk_device_add_function "elk_device_add_function()" declares such a code with a callback (@ref elk_function_fn "elk_function_fn"). It is the programmable counterpart of the config's `(function ...)`:

```c
elk_device_add_function(st.ctx, st.device, &(elk_function_t){ .name = "status-block", .id.modbus = FC_STATUS_BLOCK,
                                                  .fn = status_block, .user = &st });
```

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

In Python \ref elk::core::Device::add_function "Device.add_function(name, callback, modbus=CODE)" declares a vendor code with a callback that gets the call and returns bytes (the reply data, at most 252), an int (an exception code) or None (no response); an exception raised inside it is printed and answered with exception 04. The client side is one call, `plc.call(struct.pack(">BB", FC_STATUS_BLOCK, 1))`, which sends a raw request and returns the reply. See [functions](../modbus/user-defined-function-codes.md#programmable-from-c-and-python).

`FC_STATUS_BLOCK` is the program's constant for 0x41, `status_block` is its callback and `&st` is the `user` pointer again.

`status_block` gets the call: `call->payload.modbus.data` is one byte, the block id. It writes the reply data into `reply->data`: block id, mode, flags (high, low, running), level in cm, outflow in 0.1 m3/h and the repaired and accepted write counts. It reads them with `host_number()` (a wrapper of `elk_device_read()`) and `elk_modbus_device_read_registers()`.

The callback sets `reply->size` to reply. To refuse, it sets `reply->kind = ELK_REPLY_MODBUS_EXCEPTION` with a `reply->modbus_exception` (an unknown block id answers 3). For silence it sets `ELK_REPLY_NONE`.

The request counts in the diagnostic counters and metrics like any other, and faults and listen-only apply. See [functions](../modbus/user-defined-function-codes.md#programmable-from-c-and-python) for the rules: a unique name, a code of 1-127 that is not built in, and 8 per device.

```text
  ok   FC 0x41 returns the status block computed from the live values
  ok   FC 0x41 with an unknown block id: exception 03
```

## CANopen objects

For FC 2B/0D, @ref elk_modbus_device_add_canopen_object "elk_modbus_device_add_canopen_object()" adds an object (node 1-127, index, subindex, 1-238 bytes). @ref elk_device_read_canopen "elk_device_read_canopen()" and @ref elk_device_write_canopen "elk_device_write_canopen()" move bytes at an offset from the host.

The pump station has none. When a client reads or writes one, the access hook receives an `ELK_TARGET_CANOPEN` access with `node`, `index` and `subindex`. There are no point callbacks for CANopen objects. The protocol rules, including the extended `CE` failure codes, are in the [CANopen General Reference](../modbus/fc2b-0d-canopen-general-reference.md).

## Watching and rewriting frames

The hooks above work on requests the device understood. A *frame hook* (@ref elk_frame_fn "elk_frame_fn", installed per endpoint with @ref elk_endpoint_set_frame_hook "elk_endpoint_set_frame_hook()") sees the transport frames themselves. With it, a host can log traffic, or rewrite and drop frames to test a client against corrupt or missing answers. Fixed fault injection covers only fixed cases.

The frame hook is the counterpart of pymodbus `trace_packet`. It works on every transport: TCP (also with TLS, as plaintext), UDP, RTU (PTY, device, fd), RTU over TCP and UDP, ASCII (PTY, device, fd), and ASCII over TCP and UDP.

This example is not part of the tutorial program. The hook below prints every frame and breaks the CRC of every RTU-over-TCP answer (it uses the `elk_frame_t` described after it):

```c
static size_t
trace(void* user, elk_t* ctx, const char* endpoint, elk_frame_t* f)
{
	(void)user;
	(void)endpoint;
	printf("%s %s %zu bytes\n", f->direction == ELK_FRAME_RECEIVED ? "rx" : "tx", f->peer, f->size);
	if (f->direction == ELK_FRAME_SENT && f->framing == ELK_FRAMING_MODBUS_RTU)
		f->data[f->size - 1] ^= 0xFF;	/* break the CRC of every answer */
	return f->size;
}

elk_endpoint_set_frame_hook(ctx, endpoint, trace, NULL);
```

```python
def hook(frame):
    log.append((frame.direction.name, frame.data.hex()))
    if frame.direction == elk.FrameDirection.SENT:
        return frame.data[:-1] + bytes([frame.data[-1] ^ 0xFF])   # the client sees a wrong last byte

endpoint.set_frame_hook(hook)
```

In Python \ref elk::core::Endpoint::set_frame_hook "Endpoint.set_frame_hook()" takes a callable that gets a `Frame` (`direction`, `link`, `framing`, `peer`, `data`, `capacity`) and returns `None` to pass the frame on, the replacement bytes, or `b""` to drop it. A replacement longer than `capacity` drops the frame and logs a warning; an exception in the hook is printed and lets the frame through. To read a frame, \ref elk::core::decode_frame "decode_frame()" decodes bytes (or hex text, or the ASCII text starting with `:`) into readable text, or with `as_dict=True` into a dict; a damaged frame is not an error: `ok` is false and `errors` lists the problems (see [Decoding frames](../modbus/decoding-frames.md)).

What the hook sees, as `elk_frame_t` (`direction`, `link`, `framing`, `peer`, `data`, `size`, `capacity`):

- **Received**: once per complete frame as the transport delimits it, before any validation or decoding. That is the MBAP ADU (7-byte header plus PDU) for TCP and UDP, the RTU frame with unit id and CRC for the RTU modes, and the ASCII frame from the colon through CR LF for the ASCII modes. For UDP, every datagram that is not empty or oversized reaches the hook, well formed or not.
- **Received, RTU**: on RTU byte streams and RTU over TCP the CRC is what delimits a frame, so only frames with a valid CRC reach the hook (the hook can still break it). An RTU-over-UDP datagram is passed whole. Bytes the framer throws away before a frame exists are not shown: resynchronization garbage, partial-frame timeouts, and CR, LF and spaces between ASCII frames.
- **Sent**: once per complete encoded response, after fault injection (a `corrupt` fault is already applied) and just before it is written or queued. With a `delay` fault the hook runs when the response is built, not when the delayed bytes leave. Nothing is shown when there is no response (broadcast, `drop` fault, listen-only, bad CRC, unknown unit). An [endpoint fault](library-endpoint-faults.md) acts after the hook: the hook sees the frame as the endpoint built it, before the link delays, drops or corrupts it.
- `peer` is the client text of the request log line (`ip:port`). It is `""` on a serial byte stream.
- `data` holds `size` bytes and has room for `capacity`: 260 for MBAP, 256 for RTU and 513 for ASCII. A rewrite may lengthen a frame up to that.

The return value is the new length of the frame:

- The length it was given, or another length up to `capacity`, lets the frame go on. A received frame is then validated and decoded exactly as if the rewritten bytes had arrived. The hook can corrupt a CRC or LRC, change a register address, change the unit id. On TCP, a rewritten MBAP header that no longer fits the frame is ignored and counted as rejected, and the connection stays open.
- 0 drops the frame. A dropped received frame is treated as never received: no processing, no counters, no response. A dropped response is not sent. The TCP connection stays open, and the metrics already recorded for the request are unchanged.
- A value above `capacity` drops the frame like 0, and logs a warning.

The hook runs on the thread that calls @ref elk_step "elk_step()" or @ref elk_run "elk_run()". It must not block, and it must not close or step the endpoint; it may call `elk_device_*`. The frame and `peer` are valid only during the call. An endpoint has one hook, a new one replaces it and NULL removes it. It is not part of a config, and HTTP endpoint traffic is not shown.

To read what the hook sees, we can call @ref elk_modbus_decode_frame "elk_modbus_decode_frame()". It turns the bytes of a frame into text or JSON (every field of the ADU and the PDU, with the checksum verdict), without a context or an endpoint. It is the library side of `elk --decode` ([Decoding frames](../modbus/decoding-frames.md)). It only reads its input, so the hook may call it on `f->data`:

```c
char text[ELK_MAX_DECODE_BUFFER];
size_t len;

elk_modbus_decode_frame(f->data, f->size, ELK_MODBUS_FRAMING_AUTO, ELK_MODBUS_DIRECTION_AUTO, false, text, sizeof(text), &len);
puts(text);
```

It returns `ELK_OK`, or `ELK_ERR_FRAME` for a damaged frame (the text is complete and lists the problems). It returns `ELK_ERR_NOMEM` when the buffer is too small (`ELK_MAX_DECODE_BUFFER` always suffices), and `ELK_ERR_INVALID` for NULL arguments or a frame above 4096 bytes.

## Watching connections

A *connection hook* (@ref elk_connection_fn "elk_connection_fn", installed per endpoint with @ref elk_endpoint_set_connection_hook "elk_endpoint_set_connection_hook()") tells the host when a client connects to or leaves an endpoint. It is the counterpart of pymodbus `trace_connect`:

```c
static void
on_connection(void* user, elk_t* ctx, const char* endpoint, const elk_connection_t* c)
{
	(void)user;
	(void)endpoint;
	if (c->connected)
		printf("#%llu %s connected\n", (unsigned long long)c->id, c->peer);
	else
		printf("#%llu %s left (reason %d)\n", (unsigned long long)c->id, c->peer, c->reason);
}

elk_endpoint_set_connection_hook(ctx, endpoint, on_connection, NULL);
```

```python
endpoint.set_connection_hook(lambda c: print(c.id, c.peer, "open" if c.connected else c.reason.name))
```

In Python \ref elk::core::Endpoint::set_connection_hook "Endpoint.set_connection_hook()" takes a callable that gets a `Connection` (`connected`, `id`, `link`, `peer`, `reason`); `reason` is a `CloseReason` (`NONE` for an open event, then `PEER`, `IDLE_TIMEOUT`, `DISCONNECT_FAULT`, `TLS`, `ENDPOINT_STOP` or `ERROR`).

`elk_connection_t` holds `connected`, `id`, `link`, `peer` and `reason`. A few rules apply:

- It works for endpoints on a `ELK_LINK_TCP` link (MBAP also with TLS, RTU and ASCII). UDP, serial, PTY and fd endpoints have no connections. Setting the hook there succeeds, so a host can treat every endpoint the same, and it never fires.
- **Open**: sent when the endpoint accepts the socket, before any data and before a TLS handshake. A client refused because all 32 slots are in use is never accepted and is not reported.
- **Close**: sent exactly once for every connection that was announced, with a `reason`:
  - `ELK_CLOSE_PEER`: end of stream or hang-up.
  - `ELK_CLOSE_IDLE_TIMEOUT`.
  - `ELK_CLOSE_DISCONNECT_FAULT`.
  - `ELK_CLOSE_RESTART_FAULT`: an [endpoint restart](../config/endpoint/fault-restart.md) took the endpoint down.
  - `ELK_CLOSE_TLS`: TLS setup failure, failed handshake or handshake timeout. The open event came first.
  - `ELK_CLOSE_ENDPOINT_STOP`: the endpoint or context was closed with the client connected, including at the end of @ref elk_run "elk_run()".
  - `ELK_CLOSE_ERROR`: socket error, bad MBAP header, full receive buffer.
- Connections already open when the hook is installed are not announced and produce no close event.
- `id` is the same in the open and the close event, and the endpoint never reuses it, so a reused connection slot gets a new id. `peer` is `ip:port`, as in the log lines and in `elk_frame_t.peer`, and is valid only during the call.

The hook runs with the context lock held, on the thread that steps or closes the endpoint. It must not block, and it must not close or step the endpoint; it may call `elk_*` functions. An endpoint has one hook, a new one replaces it and NULL removes it. It is not part of a config.

## Where next

You can now react to every request, and watch the frames and connections around it. [Lifetimes and threading](library-lifetimes.md) says when a hook may run, and who owns what you hand to the library.

- [Tutorial step 4: Guard clients and keep records](../tutorial/tutorial-guard.md)
- \ref core.py "Python API reference"
