# `(endpoint (parity ...))`

Sets the tty parity of a serial line.

## Syntax

```scheme
(parity none|even|odd|mark|space)
```

## Default

`none`

## Valid in

- `rtu-pty`
- `rtu-device`
- `ascii-pty`
- `ascii-device`

## Behaviour

`mark` and `space` require `CMSPAR` support.

## Examples

```scheme
(endpoint "rtu-pty" (transport rtu-pty) (parity even) (stop-bits 1))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [data-bits](data-bits.md)
- [stop-bits](stop-bits.md)
