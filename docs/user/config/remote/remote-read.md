# `(remote-read ...)`

Queues a read of one point of a remote PLC, or of a topic of an MQTT broker, and stores the reply in a point or a variable when it arrives.

## Syntax

```scheme
(remote-read "REMOTE" (coil ADDR) (into TARGET) [(unit N)])
(remote-read "REMOTE" (discrete ADDR) (into TARGET) [(unit N)])
(remote-read "REMOTE" (input ADDR) (into TARGET) [(unit N)])
(remote-read "REMOTE" (holding ADDR) (into TARGET) [(unit N)])
(remote-read "REMOTE" (mqtt "TOPIC") (into TARGET))
```

## Default

`unit` is the `unit-id` of the [remote](remote.md).

## Valid in

- [point actions](../actions/index.md) (`on-read`, `on-write`, `define-action`)
- machine handlers (`on-enter`, `on-tick`, `on-exit`, `on-write`) and nested `when` and `unless` bodies

## Behaviour

`TARGET` is what a [`set!`](../machines/statements.md) can assign to: a point accessor such as
`(holding 7)`, `self` in an action, or a variable of the action or machine. Coils and discrete inputs
read a boolean and need a boolean target; registers read a number from 0 to 65535 and need a number
target.

The statement only queues the request. When the reply arrives, on a later step of the loop, its value
is stored in the target: in an action like a host write (the point freezes like after a client write
and no hook or point callback, machine handler or other action runs), in a machine like a `set!` (the machine owns the
point, so it cannot also be the target of an action). A reply that is an exception, a timeout or a
connection error stores nothing and changes the [state](remote-ok.md) of the remote. A read in an `on-read`
action therefore returns the value of the previous reply: the PLC is asked again each time.

When the queue is full the request is dropped, counted and logged once. A target point that cannot take
the value is logged once and the reply is otherwise ignored.

**A topic.** With an [MQTT remote](mqtt.md) the source is `(mqtt "TOPIC")` (as on the wire, 1 to 127 bytes, no wildcard) and the payload is read as what the target takes: `true`, `false`, `1` or `0` for a boolean, a number otherwise. The first read of a topic subscribes to it, so a retained message answers it at once; later reads take the last message seen, or the next one. A message of more than 64 bytes or of the wrong kind stores nothing. A remote follows at most 8 topics with 4 targets waiting for each; a read beyond that is dropped, counted and logged once.

## Errors

- `remote 'NAME' is a Modbus remote; (mqtt "TOPIC") needs an mqtt remote`, `an mqtt remote takes no (unit N)`: a topic source, as above.

- `expected (remote-read "REMOTE" (input N) (into TARGET) [(unit N)])`: the statement has three or four parts.
- `expected (into TARGET) after the remote point`: the third part is `(into ...)`.
- `a SPACE reads a boolean, the target takes a number` (and the other combination): the target type must match the point type.
- `into target must name the first address of a configured point`: in an action the target point must exist on the device.
- `unknown variable name`: `(into NAME)` needs a `var` of the action or machine.
- `a param is read-only`: a parameter cannot be a target.
- `unknown remote 'NAME'; declare it with (remote "NAME" ...)`: no such remote.

## Examples

```scheme
(remote "plc" (port 4242))

(device "device-1" (id (modbus 1))
  (point "plc-input" (id (modbus (input 0))) (static 0)
    (on-read (remote-read "plc" (input 3) (into self))))
  (point "previous-reply" (id (modbus (holding 1))) (static 0)
    (on-read (var last 0)
             (remote-read "plc" (holding 8) (into last))   ; arrives later
             (set! self last))))                           ; the previous reply
```

## See also

- [`remote-write`](remote-write.md)
- [Remotes](index.md)
