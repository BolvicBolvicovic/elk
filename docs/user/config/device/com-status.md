# `(device (com-status ...))`

Sets the status field returned by Get Com Event Counter (0x0B) and Get Com Event Log (0x0C).

## Syntax

```scheme
(com-status N)
```

## Default

`0`

## Valid in

- `(device ...)`

## Behaviour

`0` (ready) or `65535` (busy). Any other value is rejected by `--check` and at startup.

## Examples

```scheme
(device "device-1" (id (modbus 1)) (com-status 65535) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1)))
```

## See also

- [com-event](com-event.md)
