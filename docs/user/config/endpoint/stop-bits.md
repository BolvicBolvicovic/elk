# `(endpoint (stop-bits ...))`

Sets the number of tty stop bits of a serial line.

## Syntax

```scheme
(stop-bits 1|2)
```

## Default

`1`

## Valid in

- `rtu-pty`
- `rtu-device`
- `ascii-pty`
- `ascii-device`

## Examples

```scheme
(endpoint "rtu-pty" (transport rtu-pty) (parity none) (stop-bits 2))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [parity](parity.md)
- [data-bits](data-bits.md)
