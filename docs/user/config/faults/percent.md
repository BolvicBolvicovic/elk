# `(fault (percent ...))`

Sets the chance, per response, that the fault fires.

## Syntax

```scheme
(percent N)
```

## Default

`100`

## Valid in

- `(fault ...)`

## Behaviour

`N` is 0-100. It cannot be combined with [`schedule`](schedule.md). The dice follow
[`(seed N)`](../endpoint/seed.md), so the same seed repeats the same pattern.

## Examples

```scheme
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1))
  (fault (kind drop) (percent 20)))
```

## See also

- [schedule](schedule.md)
- [seed](../endpoint/seed.md)
