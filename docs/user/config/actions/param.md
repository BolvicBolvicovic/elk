# `(param ...)`

A read-only, per-use value of a defined action.

## Syntax

```scheme
(param NAME LITERAL)            ; in define-action
(ACTION (NAME LITERAL) ...)     ; in on-read / on-write: overrides
```

## Default

the literal of the `(param ...)` in the definition

## Valid in

- `(define-action ...)`

## Behaviour

`LITERAL` is a finite number, `#t` or `#f`; its type is the type of the param. A use of the action
may give a new value for any param by name; a name the action does not declare, a value of the other
type or the same name twice is an error. Inside the action a param reads like a variable, and a
`set!` on it is rejected at load time.

Each use stores its params in its own slots, so one definition can serve points with different
settings. The current values survive a device restart (variables are reset, params are not).

**Changing a param at runtime.**

A param is read-only to the action, but the host can change it while the server runs; the new value
is used from the next run of the action. A parameter is addressed by device, point, trigger
(`read` or `write`), and a boolean param takes a boolean (Python also accepts exactly 0 or 1).

- C: `elk_set_action_param(ctx, &(elk_action_param_t){ "dev", "point", ELK_ACTION_ON_READ, "step" }, &ELK_F64(5))`
  and `elk_get_action_param()`; a boolean param takes an `ELK_BOOL()` value, a number an `ELK_F64()`.
  The actions of a point and their current values are in the `actions` of `elk_point_info()`.
  A failure returns `ELK_ERR_INVALID` with the message in `elk_last_error()`.
- Python: `Device.actions()`, `Device.set_action_param("point", "read", "step", 5)` (a bool
  or a number) and `Device.get_action_param(...)`.
- HTTP, with `(control on)`: [List actions](../../observability/api/api-list-actions.md) and
  [Set an action param](../../observability/api/api-set-action-param.md); the
  [web UI](../../observability/web-ui.md) has an `Actions` panel for them.

`--check` lists every instance with its current param values.

## Errors

- `unknown param 'NAME' for action 'ACTION'`: the definition has no such param.
- `param 'NAME' takes a number` / `param 'NAME' takes a boolean`: give a value of the declared type.
- `param 'NAME' is given more than once`: give each param once.
- `a param is read-only`: use a `(var ...)` for state that the action changes.
- `param is only valid in define-action`: an inline body has variables only.
- `self is a reserved name`: pick another name.

## Examples

```scheme
(define-action "ramp-up"
  (param step 1)
  (param enabled #t)
  (when enabled (set! self (+ self step))))

(device "device-1" (id (modbus 1))
  (point "ramp" (id (modbus (holding 0))) (static 0) (on-read (ramp-up (step 10))))
  (point "ramp-disabled" (id (modbus (holding 1))) (static 0) (on-read (ramp-up (enabled #f)))))
```

## See also

- [define-action](define-action.md)
- [var](../machines/var.md)
