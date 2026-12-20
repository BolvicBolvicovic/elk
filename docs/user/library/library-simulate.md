# Host writes in C and Python

In this chapter we move the tank level, the pump, the alarms and the run time from the program, and we see how a host write differs from the write of a client.

Between steps of the [endpoint loop](library-serve.md#the-loop), the program calls `simulate(st, dt)`, which advances the process by `dt` simulated seconds and publishes the result to the device. `st` is the `struct station` of the tutorial program ([step 1](../tutorial/tutorial-device.md)). It holds the device handle `st->dev` and the process state: `level`, `pump`, `high`, `low` and `run_s`.

Nothing is computed per request. Values change when the host changes them or, for ramps and clock points, when they are read. The self-test of the tutorial program calls `simulate(st, 1.0)` directly to move simulated time without waiting.

## Reading what the client wrote

Clients drive the model through the setpoint, the mode and the run command, so the host reads them back at the start of each tick. Here `dev` is `st->dev`, and `mode`, `setpoint` and `coil` are the program's locals:

```c
mode     = host_number(ctx, device, ELK_MODBUS_HOLDING, HOLD_MODE, mode);
setpoint = host_number(ctx, device, ELK_MODBUS_HOLDING, HOLD_SETPOINT, setpoint);
elk_modbus_device_read_registers(ctx, device, ELK_MODBUS_COIL, COIL_RUN, 1, &coil);
```

There are two ways to read. @ref elk_device_read "elk_device_read()" returns the decoded value of a point, found by its name, in an @ref elk_value_t "elk_value_t": a float32 comes back as the number, not as two registers, and the member of `value` that matches the point's `type` holds it (`value.as_f32` for `ELK_TYPE_F32`). The program wraps it in `host_number()`, which returns a `double`, or a fallback if the read fails. @ref elk_modbus_device_read_registers "elk_modbus_device_read_registers()" returns raw 16-bit registers, with bits as 0 or 1, and is exact for any type.


Both take the point's first address, and both advance ramps to the current time first. Reading is a host call, so it never invokes the access hook, point callbacks or actions. The self-test writes a setpoint of 3.0 m as a client and checks that the host reads it back:

```text
  ok   FC 16 setpoint 3.0 m is accepted
  ok   the host reads the new setpoint back
```

## Publishing the process: host-owned writes

Sensor readings are what clients must not write, so at the end of `simulate()` the host publishes them with @ref elk_device_write "elk_device_write()" (`st->level`, `st->high` and `pump` are the process state computed above; the input and discrete addresses are the constants of step 1):

```c
elk_device_write(ctx, device, "level", &ELK_F32((float)st->level), ELK_WRITE_HOST_OWNED);
elk_device_write(ctx, device, "current", &ELK_U16(pump ? 85 : 0), ELK_WRITE_HOST_OWNED);
elk_device_write(ctx, device, "run-seconds", &ELK_U32((uint32_t)st->run_s), ELK_WRITE_HOST_OWNED);
elk_device_write(ctx, device, "high-alarm", &ELK_BOOL(st->high), ELK_WRITE_HOST_OWNED);
```

`elk_device_write()` with `ELK_WRITE_HOST_OWNED` is the host side of a point, like a machine output. It works on every table, including the inputs and discrete inputs and the read-only points that a client cannot write at all. The point then becomes host-owned: a ramp stops, and any client write to it gets exception 02.

The value is an @ref elk_value_t "elk_value_t" built with `ELK_BOOL()`, `ELK_U16()`, `ELK_S16()`, `ELK_U32()`, `ELK_S32()`, `ELK_F32()`, `ELK_U64()`, `ELK_S64()`, `ELK_F64()` or `ELK_TEXT()`. A number of any type goes to any numeric point that can hold it, so a float32, a u32 and a bit are set the same way, and for a bit point nonzero means on.

## Acting like a client: write

The run command coil is the client's input in manual mode, so the host must not claim it with `ELK_WRITE_HOST_OWNED`. Outside manual mode, though, the real PLC would drive it, so the host mirrors the pump into the coil with @ref elk_modbus_device_write_registers "elk_modbus_device_write_registers()" (`coil` is the value read at the start of the tick, `pump` the new pump state):

```c
if (mode != MODE_MANUAL && coil != pump)
{
	uint16_t v = pump;

	elk_modbus_device_write_registers(ctx, device, ELK_MODBUS_COIL, COIL_RUN, 1, &v);
}
```

`elk_modbus_device_write_registers()` does what a client write does. It addresses raw registers and works on every table and on read-only points, because the host plays the physical side. It turns a ramp static, runs machine on-write handlers, and fails on points that a machine drives or that `ELK_WRITE_HOST_OWNED` claimed. It leaves the point writable by clients, which is why the coil keeps working in manual mode. Like every host call, it skips the hooks, point callbacks and actions.

The two calls differ in six ways:

| | `elk_device_write` (`ELK_WRITE_HOST_OWNED`) | `elk_modbus_device_write_registers` |
|---|---|---|
| Addressing | a point's first address, decoded number | raw registers |
| Read-only point / input / discrete | works | works |
| Afterwards a client write | exception 02 (host-owned) | allowed as before |
| Ramp | stops | becomes static |
| Machines | like a machine output | runs on-write handlers |

The same call also writes a point the way a client would: `elk_device_write()` with `ELK_WRITE_AS_CLIENT` takes the decoded value of a mapped point, encodes it into the point's registers (a float32 is two) and writes them like `elk_modbus_device_write_registers()`, so a ramp turns static, machine on-write handlers run, and a point that a machine drives or the host claimed is refused. The choice is the last argument, so the meaning of a write is visible where it is made.

## Strings

A string point goes through the same two calls with a value of type `ELK_TYPE_STRING`. @ref elk_device_read "elk_device_read()" copies the text up to the first NUL into the buffer you set in `text` and `text_capacity`, and fails when the buffer cannot hold the text plus the terminator. @ref elk_device_write "elk_device_write()" with `ELK_TEXT("...")` replaces the text, NUL padded.

Unlike a number, a string does not become host-owned: clients can still write the registers, and a restart restores the configured text. A number written to a string point, or text written to a numeric one, fails.

```text
  ok   the host reads the site name with elk_device_read
```

## The same in Python

Here is the smallest model in Python. It reads a setpoint that a client could have written, moves a level towards it, and publishes the level:

```python
import elk

with elk.Context() as ctx:
    dev = ctx.add_device(1, "pump-station")
    dev.add_point("holding", 0, "f32", 2.5)   # setpoint: a client may write it
    dev.add_point("input", 0, "f32", 2.0)     # level: only the host measures it

    level = 2.0
    for second in range(3):
        setpoint = dev.get_value("holding-0")          # what a client wrote, decoded
        level += (setpoint - level) * 0.5               # the process model
        dev.set_value("input-0", level)                # publish the measurement
        print(f"t={second + 1} s  setpoint {setpoint}  level {dev.get_value('input-0'):.3f}")
```

```text
t=1 s  setpoint 2.5  level 2.250
t=2 s  setpoint 2.5  level 2.375
t=3 s  setpoint 2.5  level 2.438
```

\ref elk::core::Device::get_value "Device.get_value()" reads the decoded value of a point (what a client wrote is what it returns next), and \ref elk::core::Device::set_value "Device.set_value()" publishes what the plant measures: the point becomes host-owned, exactly like `elk_device_write()` with `ELK_WRITE_HOST_OWNED`. \ref elk::core::Device::write "Device.write()" and \ref elk::core::Device::read "Device.read()" are the raw-register versions (they behave as a client request, without the network), like `elk_modbus_device_write_registers()`. A real program runs the loop between the steps of its endpoint, as the [tutorial](../tutorial/tutorial-simulate.md) does.

## Where next

The station now moves by itself, and clients can read and write it. [Hooks](library-hooks.md) is the other half: your code runs when a client reads or writes, and can refuse the request.

- [Tutorial step 3: Make it behave](../tutorial/tutorial-simulate.md) runs these calls in a full plant model.
- \ref core.py "Python API reference"
