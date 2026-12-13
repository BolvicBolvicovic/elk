# `(remote-age-ms ...)`

The number of milliseconds since a remote PLC last answered.

## Syntax

```scheme
(remote-age-ms "REMOTE")
```

## Default

4294967295 until the first reply.

## Valid in

- any [expression](../machines/expressions.md) of a point action or a machine

## Behaviour

The age is measured from the last reply, including a Modbus exception reply, to the time of the
request that runs the expression. Before the PLC has ever answered it is 4294967295, so a comparison
such as `(> (remote-age-ms "plc") 2000)` is true for a PLC that is down from the start; clamp it with
`min` before storing it in a 16-bit register.

## Errors

- `expected (remote-age-ms "REMOTE")`: one string operand.
- `unknown remote 'NAME'; declare it with (remote "NAME" ...)`: no such remote.

## Examples

```scheme
(remote "plc" (port 4242))

(device "device-1" (id (modbus 1))
  (point "plc-silence" (id (modbus (holding 0))) readable writable (static 0)                      ; seconds since the PLC answered, 65535 at most
    (on-read (set! self (min 65535 (floor (/ (remote-age-ms "plc") 1000)))))))
```

## See also

- [`remote-ok?`](remote-ok.md)
- [Remotes](index.md)
