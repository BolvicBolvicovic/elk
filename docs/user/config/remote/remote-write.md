# `(remote-write ...)`

Queues a write of one coil or holding register of a remote PLC, or of a topic of an MQTT broker; it is sent, not awaited.

## Syntax

```scheme
(remote-write "REMOTE" (coil ADDR) EXPR [(unit N)])
(remote-write "REMOTE" (holding ADDR) EXPR [(unit N)])
(remote-write "REMOTE" (mqtt "TOPIC") EXPR)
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

**A topic.** With an [MQTT remote](mqtt.md) the target is `(mqtt "TOPIC")`, the topic as on the wire (no `address:port` root is added), 1 to 127 bytes without `+` or `#`. A boolean is published as `true` or `false`, a number as its shortest text, at the remote's `qos` and `retain`; there is no range limit and no `unit`. Up to 2 KiB of writes wait while the broker is away or slow; a write beyond that is dropped, counted and logged once.

## Errors

- `remote 'NAME' is a Modbus remote; (mqtt "TOPIC") needs an mqtt remote`, `an mqtt remote takes no (unit N)`, `the topic must be 1 to 127 bytes without '+' or '#'`: a topic target, as above.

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
  (point "start" (id (modbus (coil 0))) (static #f)
    (on-write (remote-write "plc" (coil 5) self)))             ; forward the coil
  (point "setpoint" (id (modbus (holding 0))) (static 0)
    (on-write (remote-write "plc" (holding 5) (* 2 self) (unit 2)))))
```

## See also

- [`remote-read`](remote-read.md)
- [Remotes](index.md)
