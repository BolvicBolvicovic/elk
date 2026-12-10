# `(endpoint (data-bits ...))`

Sets the number of tty data bits of a serial ASCII line.

## Syntax

```scheme
(data-bits 7|8)
```

## Default

`8`

## Valid in

- `ascii-pty`
- `ascii-device`

## Behaviour

ASCII ttys default to 8N1. `(data-bits 7)` with `(parity even)` selects traditional 7E1 Modbus ASCII;
this does not change the framing.

## Examples

```scheme
(endpoint "ascii-pty" (transport ascii-pty) (data-bits 7) (parity even) (stop-bits 1))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [parity](parity.md)
- [stop-bits](stop-bits.md)
