# `(endpoint (rts-active ...))`

Sets the polarity of RTS in the [RS-485 kernel and rts modes](rs485.md).

## Syntax

```scheme
(rts-active high|low)
```

## Default

`high`

## Valid in

- `rtu-device`
- `ascii-device`

## Behaviour

`high` asserts RTS while the endpoint sends and drops it afterwards, the usual wiring. `low` does the
opposite: RTS is asserted while the endpoint receives. Only used with `(rs485 kernel)` and `(rs485 rts)`.
The Windows RTS toggle mode of `kernel` only knows `high`, so `low` makes the endpoint fail to start there;
`rts` handles both polarities on every platform.

## Examples

```scheme
(endpoint "rtu-device" (transport rtu-device) (path "/dev/ttyS1") (rs485 kernel) (rts-active low))
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [rs485](rs485.md)
- [rts-delay-before-us](rts-delay-before-us.md)
- [rts-delay-after-us](rts-delay-after-us.md)
