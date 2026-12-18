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
(endpoint "rtu-pty" (link pty) (modbus rtu) (parity none) (stop-bits 2))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [parity](parity.md)
- [data-bits](data-bits.md)
