# Devices and points

A device is the thing elk pretends to be: a pump station, a boiler, a meter. This page explains what a device holds and how a point turns into the values a client reads, whatever protocol the client speaks.

## One device, several names

Think of a device as a list of named signals. The flow of a pump, the level of a tank, a switch: each one is a **point**. The device does not care how a client asks for a point. It keeps the value, and each protocol gets its own way to find it.

That is why a device carries an **id** for each protocol that should reach it:

```scheme
(device "boiler"
  (id (modbus 17) (mqtt "/boiler"))
  (point "temperature"
    (id (modbus (holding 0)) (mqtt "/temperature"))
    (type float32) (static 3.14)))
```

A Modbus master reads this point as holding register 0 of unit 17. An MQTT client sees it at a topic built from the device prefix and the point topic. Both read the same value, because there is only one point. Modbus and MQTT are the protocols elk speaks today; a point carries one id for each protocol that should reach it, and none of them is required.

## From a value to registers

Modbus has no idea what a float is: it moves 16-bit registers. So a point also says how its value is laid out. `(type float32)` means two registers, and a word and byte order says which comes first. An MQTT client never sees any of this; the payload is the value as text, such as `3.14`.

The layout is a reason to keep the value and its encoding apart. You describe the value once, and elk encodes it for whoever asks.

## Values that change

A point with `(static 42)` never moves. Most devices are more interesting than that, so a point can have a **behaviour** that decides the value at each moment:

- `static` is a fixed value.
- `ramp` climbs from one number to another and wraps, bounces or holds.
- `sine` swings around a centre.
- `lag` follows a setpoint the way a heater follows a thermostat.
- `clock` reads a field of the wall-clock time.

Noise and aging (`degradation`) can be added on top of any of them. A point has at most one of the five behaviours. The [behaviour reference](../config/behaviours/index.md) lists every key.

## Values that clients write

A coil or holding point accepts writes from a client unless its `(access ...)` is `read-only` or `private`. A point can also run an **action** when it is written, such as writing the value on to a real PLC; that is the subject of [Endpoints and remotes](endpoints-and-remotes.md).

## Machines

When a value depends on other values, a behaviour is not enough. A **machine** is a small state machine written in the config: a motor that is stopped, starts when a point says so, and trips when the current climbs too high. Machines are how a config holds logic without code. [Machines and actions](machines-and-actions.md) explains when to use one, and the [tutorial](../tutorial/tutorial-simulate.md) builds one.

## Where next

A device is only half of a simulation: the pages below explain how clients reach it, how it fails, and the keys that describe it.

- [Endpoints and remotes](endpoints-and-remotes.md)
- [Faults](faults.md)
- [Config reference: device](../config/device/index.md) and [points](../config/points/index.md)
