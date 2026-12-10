# `(remote-write ...)`

Queues a write of one coil or holding register of a remote PLC; it is sent, not awaited.

## Syntax

```scheme
(remote-write "REMOTE" (coil ADDR) EXPR [(unit N)])
(remote-write "REMOTE" (holding ADDR) EXPR [(unit N)])
```

## Default

`unit` is the `unit-id` of the [remote](remote.md).

## Valid in

- [point actions](../actions/index.md) (`on-read`, `on-write`, `define-action`)
- machine handlers (`on-enter`, `on-tick`, `on-exit`, `on-write`) and nested `when` and `unless` bodies

## Behaviour

The value is evaluated when the statement runs. A coil takes a boolean (function code 05); a holding
register takes a number (function code 06), rounded to the nearest whole number, which must be in
-32768 to 65535 (a negative number is sent as its 16-bit two's complement). A value outside that range
fails like any failed expression: an action answers the request with exception 04, a machine skips the statement, and the failure is logged once.

The request is put in the queue of the remote and the statement ends; the answer of the PLC is only
counted. When the queue is full the request is dropped, counted and logged once. The writes of one
remote are sent in the order they were queued. `(unit N)` (1 to 247) asks another unit behind the same
connection, for example a gateway in front of several devices.

## Errors

- `expected (remote-write "REMOTE" (holding N) VALUE [(unit N)])`: the statement has three or four parts.
- `the remote must be named by a string like "plc"`: write the name in quotes.
- `unknown remote 'NAME'; declare it with (remote "NAME" ...)`: no such remote in the file or the context.
- `a remote can only be written at a coil or a holding register`: discrete inputs and input registers are read-only.
- `the value of a coil must be a boolean` / `the value of a holding must be a number`: no implicit conversion.
- `expected the option (unit N) with N from 1 to 247`: the optional last part.
- `integer operand out of range`: a holding value outside -32768 to 65535 fails the statement when it runs (see above).

## Examples

```scheme
(remote "plc" (port 4242))

(device "device-1" (id (modbus 1))
  (point "coil-1" (id (modbus (coil 0))) readable writable (static #f)
    (on-write (remote-write "plc" (coil 5) self)))             ; forward the coil
  (point "holding-1" (id (modbus (holding 0))) readable writable (static 0)
    (on-write (remote-write "plc" (holding 5) (* 2 self) (unit 2)))))
```

## See also

- [`remote-read`](remote-read.md)
- [Remotes](index.md)
