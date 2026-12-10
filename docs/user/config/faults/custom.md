# `(fault (kind custom) ...)`

A fault whose effect you write yourself: statements that run before a matching request is processed and may change what the request then reads.

## Syntax

```scheme
(fault (kind custom)
  (name "NAME")
  [(target (coil A) | (discrete A) | (input A) | (holding A))]  ; default: the whole device
  [(percent N) | (schedule (step (after-ms N) (count N)) ...)
   | (every N) [(fire K)]]                                      ; default percent 100
  [(function-codes FC ...)]                                     ; up to 8, default all
  [(address FIRST LAST)]                                        ; device target only
  (do STATEMENT ...)                                            ; when the fault fires
  [(else STATEMENT ...)])                                       ; when it matches but does not fire
```

## Default

`percent 100`, a device target, every function code and every address.

## Valid in

- `(device ...)` (not in the `(state ...)` of a [machine](../machines/state-fault.md))

## Behaviour

Unlike the other [fault kinds](fault.md), which only change the response, a custom fault runs before
the request is processed (before access hooks, point callbacks and [point actions](../actions/index.md)). What it writes
is therefore what the request reads. A device has at most 4 custom faults, each with a unique `name`
(1 to 31 letters, digits, `_` and `-`), and any number of them can sit next to one fault of each
built-in kind.

**Which requests match.** A request matches when it passes the `function-codes` filter and the target.
With the default device target, the optional `(address FIRST LAST)` keeps the requests whose address range
overlaps it, and requests without a table range (diagnostics, identification, file records, FIFO, CANopen,
user-defined function codes) match only when there is no address filter. With `(target (holding A))`
(or `coil`, `discrete`, `input`) the request must read or write that table and overlap the addresses of
the point that starts at `A`; the point must be configured there, and `address` is not allowed. A request
that does not match never rolls the dice, never advances `every` or a schedule and never runs a body.

**When it fires.** The trigger is `percent` (the dice follow [`(seed N)`](../endpoint/seed.md)), a
[schedule](schedule.md), or `every N` with `fire K`: of each `N` matching requests the first `K` fire
(`fire` defaults to 1, N is 2 to 65535, K is 1 to N-1). A fired request runs the `do` statements; a matching
request that does not fire runs the `else` statements, if there are any, so the fault can undo what it did.
Custom faults are decided in the order they are written, before the built-in kinds.

**Statements.** `do` and `else` take the statements of [point actions](../actions/index.md) (`set!`, `when`,
`unless`, `remote-write`, `remote-read`) with the same expressions and limits: a fixed evaluation budget, no
allocation, never blocking. A fault has no `var` or `param`. `self` is the point of the `target` and is an error
with a device target. Writes behave like action writes: a point written by a statement freezes like after a
Modbus write (a ramp stops moving), and no hook, point callback, action or machine `on-write` runs. A `set!` target must not be
driven by a machine; this is checked when the file is read.

**Failures.** When a statement fails (budget exceeded, division by zero, a remote that is not ready) the rest of the body is
skipped and the failure is logged once per kind at warning level and, for each fired request, at debug level
(`--verbose`) as `custom fault NAME (unit U): handler failed`. Unlike a failing point action, the request is
still served normally, never with exception 04.

**Not decided.** Broadcasts, devices in listen-only mode and [gateway devices](../device/gateway.md) never decide
a custom fault: the body does not run for them.

A fired custom fault is counted in `elk_device_faults_total{kind="custom"}`. From C and Python, the
same faults are built with a handler of your own code; see [custom faults in C](../../library/library-device.md#custom-faults)
and [in Python](../../python/python-device.md#custom-faults).
With `(control on)`, the [HTTP control API](../../observability/api/api-list-faults.md) lists them and
[clears one by name](../../observability/api/api-clear-fault.md); it cannot create them.

## Errors

- `missing required option (name ...)`: a custom fault needs a `(name "...")`.
- `missing required option (do ...)`: a custom fault needs a `(do ...)` body.
- `do needs at least one statement` / `else needs at least one statement`: write a statement, or drop `(else)`.
- `custom fault name must not be empty` / `custom fault name must be at most 31 characters` / `custom fault name may only contain letters, digits, '_' and '-'`: fix the name.
- `device already has a custom fault named 'N'`: names are unique per device.
- `a device can have at most 4 custom faults`: remove one.
- `delay-ms is not valid for kind custom`: also `code` and `mode`; write the change as statements.
- `name is only valid for kind custom`: also `target`, `every`, `fire`, `function-codes`, `address`, `do` and `else`, on a built-in kind.
- `percent cannot be combined with every` / `percent cannot be combined with schedule` / `every cannot be combined with schedule`: use one trigger.
- `fire needs (every N)`: add `(every N)` or drop `fire`.
- `address is only valid with a device target`: a point target already names its addresses.
- `must name the first address of a configured point`: the `target`, or a point a statement names, is not configured at that address.
- `expected (target (holding ADDRESS))`: the space is `coil`, `discrete`, `input` or `holding`.
- `self needs a custom fault with a (target ...) point`: add a `target`, or name the point in the statement.
- `is driven by a machine`: a `set!` target of the fault is written by a machine.
- `custom faults are only valid in a device, not in a machine state`: move the fault out of `(state ...)`.

## Examples

Two points that follow each other, decoupled while the fault fires. Reading holding 1 normally copies
holding 0, unless coil 0 is on; the fault turns coil 0 on for two of every three reads of holding 1, so
those reads return the value holding 1 had before.

```scheme
(device "device-1" (id (modbus 1))
  (point "holding-1" (id (modbus (holding 0))) readable writable (static 100))
  (point "coil-1" (id (modbus (coil 0))) readable writable (static #f))
  (point "holding-2" (id (modbus (holding 1))) readable writable (static 100)
    (on-read (unless (coil 0) (set! self (holding 0)))))
  (fault (kind custom) (name "decouple")
    (target (holding 1))
    (every 3) (fire 2)
    (do   (set! (coil 0) #t))
    (else (set! (coil 0) #f))))
```

A glitch on a register that returns to normal when the fault does not fire, on every tenth read:

```scheme
(device "device-1" (id (modbus 1))
  (point "holding-1" (id (modbus (holding 0))) readable writable (static 100))
  (fault (kind custom) (name "glitch")
    (function-codes 3) (address 0 0)
    (every 10)
    (do   (set! (holding 0) 65535))
    (else (set! (holding 0) 100))))
```

## See also

- [fault](fault.md)
- [percent](percent.md)
- [schedule](schedule.md)
- [point actions](../actions/index.md)
