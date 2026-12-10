# `(endpoint (rts-delay-after-us ...))`

Sets how long RTS is held after the last bit of a transmission in the [RS-485 kernel and rts modes](rs485.md).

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

Keeps the driver enabled until the last character has left the line. With `(rs485 kernel)` the driver
takes whole milliseconds, so the value is rounded up (1500 becomes 2 ms), and the Windows RTS toggle
mode has no delays, so a nonzero value makes the endpoint fail to start there. With `(rs485 rts)` the
delay is exact microseconds, counted from the moment the last bit has left the UART.

## Examples

```scheme
(endpoint "rtu-device" (transport rtu-device) (path "/dev/ttyS1") (rs485 kernel) (rts-delay-after-us 2000))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [rs485](rs485.md)
- [rts-active](rts-active.md)
- [rts-delay-before-us](rts-delay-before-us.md)
