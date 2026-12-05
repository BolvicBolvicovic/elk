# `(server (rts-delay-before-us ...))`

Sets how long RTS is held before the first bit of a transmission in [RS-485 kernel mode](rs485.md).

## Syntax

```scheme
(rts-delay-before-us N)
```

`N` is 0 to 100000 microseconds.

## Default

`0`

## Valid in

- `rtu-device`
- `ascii-device`

## Behaviour

Gives a slow transceiver time to switch to transmit before data goes out. The driver takes whole
milliseconds, so the value is rounded up (1500 becomes 2 ms). Only used with `(rs485 kernel)`. The
Windows RTS toggle mode has no delays, so a nonzero value makes the server fail to start there.

## Examples

```scheme
(server (mode rtu-device) (path "/dev/ttyS1") (rs485 kernel) (rts-delay-before-us 2000))
(device (unit-id 1) (holding 0 (static 1)))
```

## See also

- [rs485](rs485.md)
- [rts-active](rts-active.md)
- [rts-delay-after-us](rts-delay-after-us.md)
