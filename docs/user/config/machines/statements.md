# Machine statements

The statements a handler can contain: `set!`, `when` and `unless`, and the [remote](../remote/index.md) statements `remote-write` and `remote-read`.

## Syntax

```scheme
(set! TARGET EXPR)
(when EXPR STATEMENT ...)
(unless EXPR STATEMENT ...)
(remote-write "REMOTE" (holding ADDR) EXPR)      ; see Remotes
(remote-read "REMOTE" (input ADDR) (into TARGET))
```

## Valid in

- `on-enter`, `on-tick`, `on-exit` and `on-write` handlers, and nested in guards

## Behaviour

`TARGET` is a variable name or a [point accessor](points.md). A guard runs its body when its condition
is true (`when`) or false (`unless`); guards can nest. The condition must be a boolean, and `set!` needs
matching types. At most 128 statements per machine, nested ones included.

[`remote-write`](../remote/remote-write.md) and [`remote-read`](../remote/remote-read.md) queue a request to a real PLC and return at once; a `remote-read` fills its `into` target (a point or a variable) when the reply arrives, so a machine that polls the PLC should guard the call, because every tick queues one.

## Examples

```scheme
(device "device-1" (id (modbus 1))
  (point "coil-1" (id (modbus (coil 0))) readable writable)
  (point "holding-1" (id (modbus (holding 0))) readable writable (static 0))
  (machine m
    (initial a)
    (var n 0)
    (state a
      (on-tick (set! n (+ n 1))
               (when (> n 3) (set! (coil 0) #t))
               (unless (> n 3) (set! (coil 0) #f))))))
```

## See also

- [point actions](../actions/index.md), which use the same statements on a single point
- [expressions](expressions.md)
- [point ownership](points.md)
