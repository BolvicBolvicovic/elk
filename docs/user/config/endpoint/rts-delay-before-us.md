# `(endpoint (rts-delay-before-us ...))`

Sets how long RTS is held before the first bit of a transmission in the [RS-485 kernel and rts modes](rs485.md).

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

Gives a slow transceiver time to switch to transmit before data goes out. With `(rs485 kernel)` the
driver takes whole milliseconds, so the value is rounded up (1500 becomes 2 ms), and the Windows RTS
toggle mode has no delays, so a nonzero value makes the endpoint fail to start there. With
`(rs485 rts)` the delay is exact microseconds on every platform (waits longer than 2 ms go through
the endpoint's poll deadline and shorter ones are spun, so they are as precise as the clock allows).

## Examples

```scheme
(endpoint "rtu-device" (transport rtu-device) (path "/dev/ttyS1") (rs485 kernel) (rts-delay-before-us 2000))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [rs485](rs485.md)
- [rts-active](rts-active.md)
- [rts-delay-after-us](rts-delay-after-us.md)
