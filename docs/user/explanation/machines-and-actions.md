# Machines and actions

A behaviour moves one point on its own: a ramp climbs, a sine swings. Real devices are more tangled than
that. A pump starts because the level is high, the level then falls because the pump runs, and a
setpoint that a client writes changes when both happen. This page explains the two ways a config holds
that kind of logic without any code, and when to use which.

## A machine owns some points

A *machine* is a small state machine that you write in the config. It has *states*, such as `stopped`
and `running`, *transitions* that say when to move from one to the other, and handlers that run in a
state and write points. This is the pump of the tutorial, shortened:

```scheme
(machine pump
  (initial stopped)
  (state stopped
    (on-enter (set! (discrete 2) #f))
    (on-tick  (set! (input 0) (+ (input 0) 0.02))))
  (state running
    (on-enter (set! (discrete 2) #t))
    (on-tick  (set! (input 0) (- (input 0) 0.04))))
  (transition stopped running (when (> (input 0) 2.8)))
  (transition running stopped (when (< (input 0) 2.2))))
```

Read it as a story: the pump starts `stopped` and the tank fills; once the level passes 2.8 the pump
moves to `running`, switches the "pump running" bit on and the tank empties; below 2.2 it stops again.
Inside a handler, `(input 0)` and `(discrete 2)` name points by their table and address, and `set!`
writes one. The machine is the only writer of the points it sets: a client that writes one of them is
refused, so the simulation stays in control.

A machine advances every time its device ticks, which is every step of the loop (see
[How elk runs](how-elk-runs.md)). `(elapsed-ms)` gives the time since it last ran, so a value that
should change by 2 cm per second can be written as `(* 0.02 (elapsed-ms))` over 1000, and the result
does not depend on how often it runs. A transition can also wait for a deadline with `(after-ms ...)`,
fixed or random from the [seed](../config/endpoint/seed.md).

## An action hangs on one point

A *point action* is attached to a single point and runs when a Modbus client reads or writes it. Use one
when the logic belongs to that point and not to a process: a counter that grows with every poll, a
register derived from another one at read time, a coil that resets a counter when it is written.

```scheme
(point "poll-count" (id (modbus (input 5))) readable (static 0)
  (on-read (set! self (+ self 1))))
(point "reset-count" (id (modbus (coil 0))) readable writable
  (on-write (when self (set! (input 5) 0))))
```

The first point counts how many times a client read it. In the second, `self` is the value just written,
so writing the coil on resets the counter. An action that is needed on many points is defined once with
`define-action` and takes parameters. An action runs after the write was stored, so it can put a value
back but cannot refuse the write; to refuse a write, give the point a `range`.

## Which one to use

| You want | Use |
|---|---|
| A process with phases (start, run, trip, recover) | a machine |
| Several points that change together over time | a machine |
| A reaction to one point being read or written | an action |
| A fixed rule for the value of one point | a [behaviour](../config/behaviours/index.md), or a `range` |
| Logic your own code must compute | a hook or callback in [C](../library/library-hooks.md) or [Python](../python/python-hooks.md) |

Machines and actions are how a config holds logic without code, and that is also their limit: they have
no loops, no functions of your own and a budget per tick, and they run only for the requests and values
they are written for. When a rule outgrows that, move it into a C or Python program, which has
everything a machine has and more.

## Next

The [tutorial](../tutorial/tutorial-simulate.md) builds the pump in full, and the reference lists
every key of [machines](../config/machines/index.md) and [actions](../config/actions/index.md).
