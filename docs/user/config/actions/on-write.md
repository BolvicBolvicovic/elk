# `(holding (on-write ...))`

Runs an action after a Modbus client wrote the point.

## Syntax

```scheme
(on-write (ACTION (PARAM VALUE) ...))     ; a defined action
(on-write (var NAME LITERAL) ... STATEMENT ...)   ; an inline body
```

## Default

none

## Valid in

- `(point ...)`, a writable coil or holding point

## Behaviour

The body is as for [on-read](on-read.md). It is only valid on coils and holding registers that are
not read-only for clients (a mapped coil or holding point without `(access read-only)` or `(access private)`), and a point has at most one. After a client write was applied (FC 05, 06,
15, 16, 22, and the write half of FC 23) every point that overlaps the written range runs its
`on_write` callback of a C or Python program (see
[machines and actions in code](../../library/library-device.md#machines-and-actions-in-code)) followed
by its on-write action, in address order, after the device's post-write hook. `self` reads the value
just stored. A callback cannot end the request and the write stays applied whatever it does. Writes
that were vetoed or failed, and host writes, never run callbacks or actions.

If an action fails the request is answered with exception 04 but the write stays applied, as with a
failing host read hook. Writing a point from the action does not run the callbacks, actions, machine
on-write handlers or hooks of the points it changes.

## Errors

- `on-write is only valid on coil and holding points`: inputs and discrete inputs cannot be written by clients.
- `on-write is only valid on a writable point`: remove `(access read-only)` or `(access private)`, or remove the action.
- `on-write needs a single point (remove (count N))`: attach actions to each point separately.
- `on-write needs a body`: give a defined action or statements.
- `NAME is a defined action; call it as a form: (NAME)`: a bare action name is not a body; wrap it in a form, with optional `(param value)` overrides.
- `expected a defined action like (counter (step 5)) or statements like (set! v 1), got X`: the body must be one form — a defined action or an inline body — not `X`.

## Examples

```scheme
(device "device-1" (id (modbus 1))
  (point "setpoint" (id (modbus (holding 0))) (static 5))
  (point "reset" (id (modbus (coil 0))) (static #f)
    (on-write (when self
                (set! (holding 0) 0)
                (set! self #f)))))        ; a self-clearing reset coil
```

## See also

- [on-read](on-read.md)
- [machine on-write](../machines/on-write.md)
- [self](self.md)
