# Host writes in Python

In this page we make the simulated station behave like a plant: the tank level follows the pump and the alarms follow the level, all driven from the program. We also see how a host write differs from a client write.

A Modbus client sees a device only through its tables. The *process* behind them (water in, water out, a motor drawing current) is yours to model, and the host side of the API is how you drive it. Nothing is computed per request: values change when the host changes them or, for ramps, when they are read.

Here is the smallest model. It reads a setpoint that a client could have written, moves a level towards it, and publishes the level:

```python
import elk

with elk.Context() as ctx:
    dev = ctx.add_device(1, "pump-station")
    dev.add_point("holding", 0, "f32", 2.5)   # setpoint: a client may write it
    dev.add_point("input", 0, "f32", 2.0)     # level: only the host measures it

    level = 2.0
    for second in range(3):
        setpoint = dev.get_value("holding", 0)          # what a client wrote, decoded
        level += (setpoint - level) * 0.5               # the process model
        dev.set_value("input", 0, level)                # publish the measurement
        print(f"t={second + 1} s  setpoint {setpoint}  level {dev.get_value('input', 0):.3f}")
```

```text
t=1 s  setpoint 2.5  level 2.250
t=2 s  setpoint 2.5  level 2.375
t=3 s  setpoint 2.5  level 2.438
```

The loop reads with `get_value()` and publishes with `set_value()`. A real program runs it between the steps of its endpoint, as the [tutorial](../tutorial/tutorial-simulate.md) does. The two calls are not symmetric, and the next section says why.

## Two kinds of write

The station has two sources of change, and elk keeps them apart:

- **Clients** change what a real client may change: setpoint, mode and run command. What they write is
  what \ref elk::core::Device::get_value "Device.get_value()" returns next, so the host reads
  its inputs the same way.
- **The host** (your process model) changes what the plant would measure, with
  \ref elk::core::Device::set_value "Device.set_value()". The point becomes *host-owned*: a ramp
  stops moving it, a client write to it is refused with exception 02, and `read_only` is ignored. This is what you
  want for the level, the flows and the alarms.

\ref elk::core::Device::write "Device.write()" and \ref elk::core::Device::read "Device.read()"
are the raw-register versions (they behave as a client request, without the network), useful to
check the encoding.

## Where next

The loop that drives the plant is ordinary Python. [Hooks](python-hooks.md) is the next page: it lets your code react when a client writes. The C version, the tutorial step and the reference show the same calls.

- [Host writes in C](../library/library-simulate.md) has the same calls in C.
- [Tutorial step 3: Make it behave](../tutorial/tutorial-simulate.md) runs them in a full plant model.
- \ref core.py "Python API reference"
