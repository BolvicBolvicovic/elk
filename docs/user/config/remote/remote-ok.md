# `(remote-ok? ...)`

A boolean that is true while the last request to a remote PLC got a reply.

## Syntax

```scheme
(remote-ok? "REMOTE")
```

## Default

false until the first reply.

## Valid in

- any [expression](../machines/expressions.md) of a point action or a machine

## Behaviour

The state changes when a request completes: a reply, including a Modbus exception reply, makes it true; a
timeout (after the retries), a refused or lost connection or a malformed reply makes it false. Requests
that are queued or in flight do not change it. It stays false while the remote has never been asked.

Use it to make the simulated slave reflect the link, for example a status coil, or to stop writing to a
PLC that is down:

```scheme
(point "coil-1" (id (modbus (coil 9))) readable writable (static #f) (on-read (set! self (remote-ok? "plc"))))
```

## Errors

- `expected (remote-ok? "REMOTE")`: one string operand.
- `unknown remote 'NAME'; declare it with (remote "NAME" ...)`: no such remote.

## Examples

```scheme
(remote "plc" (port 4242))

(device "device-1" (id (modbus 1))
  (point "holding-1" (id (modbus (holding 0))) readable writable (static 0)
    (on-write (when (remote-ok? "plc")
                (remote-write "plc" (holding 0) self)))))
```

## See also

- [`remote-age-ms`](remote-age-ms.md)
- [Remotes](index.md)
