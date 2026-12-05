# `(server (rts-delay-after-us ...))`

Sets how long RTS is held after the last bit of a transmission in [RS-485 kernel mode](rs485.md).

## Syntax

```scheme
(rts-delay-after-us N)
```

`N` is 0 to 100000 microseconds.

## Default

`0`

## Valid in

- `rtu-device`
- `ascii-device`

## Behaviour

Keeps the driver enabled until the last character has left the line. The driver takes whole
milliseconds, so the value is rounded up (1500 becomes 2 ms). Only used with `(rs485 kernel)`. The
Windows RTS toggle mode has no delays, so a nonzero value makes the server fail to start there.

## Examples

```scheme
(server (mode rtu-device) (path "/dev/ttyS1") (rs485 kernel) (rts-delay-after-us 2000))
(device (unit-id 1) (holding 0 (static 1)))
```

## See also

- [rs485](rs485.md)
- [rts-active](rts-active.md)
- [rts-delay-before-us](rts-delay-before-us.md)
