# `(static VALUE)`

Gives a point a value that never changes by itself.

## Syntax

```scheme
(static VALUE)
```

## Default

`0` (or off for bit tables) when a point has no behaviour

## Valid in

- `(point ...)`

## Behaviour

Bit tables take `on` or `off`; registers take a number (see [type](../points/type.md) for ranges and
non-finite values, and [strings](../points/string.md) for text).

## Errors

- `a point can have only one of (static ...), (ramp ...), (sine ...), (lag ...) and (clock ...)`: choose one.

## Examples

```scheme
(device "device-1" (id (modbus 1))
  (point "voltage" (id (modbus (holding 0))) readable writable (static 230))
  (point "power-factor" (id (modbus (input 2))) readable (type float32) (static 0.97))
  (point "enabled" (id (modbus (coil 0))) readable writable (static on)))
```

## See also

- [ramp](ramp.md)
- [client writes](client-writes.md)
