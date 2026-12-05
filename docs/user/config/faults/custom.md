# `(fault (kind custom))`

A fault you build yourself: pick when it fires, which requests it looks at and what it does to the response, such as replaying an old answer, swapping two registers or answering only some requests.

## Syntax

```scheme
(fault
  (kind custom)
  (name "NAME")
  [(percent N) | (schedule (step (after-ms N) (count N)) ...) | (every N) [(fire K)]]
  [(function-codes N ...)]
  [(address FIRST LAST)]
  (effect stale)
  (effect swap A B)
  (effect set ADDRESS VALUE)
  (effect drop)
  (effect delay-ms N)
  (effect exception N))
```

Every `(effect ...)` line is optional on its own, but at least one is required and at most four are allowed.

## Default

`percent 100`, every function code, every address.

## Valid in

- `(device ...)`, every mode
- not inside the `(state ...)` of a machine: custom faults belong to the device and are rejected there

## Behaviour

Custom faults can also be set and cleared at runtime through the [HTTP control API](../../observability/api/api-set-custom-fault.md), the C library and Python.

A device can have up to 4 custom faults, in addition to its built-in ones. Each needs a unique `name` of 1 to 31 letters, digits, `_` or `-`. Unlike the built-in kinds, several custom faults are allowed.

**Triggers.** Exactly one of three:

- `(percent N)`: chance per matching request, 0 to 100, see [percent](percent.md). This is the default.
- `(schedule ...)`: deterministic steps, see [schedule](schedule.md).
- `(every N)` with `(fire K)`: of each N consecutive matching requests the first K fire (N 2 to 65535, K 1 to N-1, default 1). `(every 3) (fire 2)` fires on requests 1 and 2 and lets the third through, then repeats.

**Filters.** A request is only considered when it passes both filters:

- `(function-codes 3 4)`: up to 8 function codes (1 to 127); without it every function code matches.
- `(address FIRST LAST)`: the request's address range (start to start + quantity - 1) must overlap FIRST..LAST inclusive. Requests that have no address range, such as FC 08, never match when an address range is set.

A request that does not match neither rolls the dice nor advances `every` or a schedule.

**Effects**, applied in the order written to the response of a request that fired:

| Effect | What it does |
|---|---|
| `stale` | On FC 01, 02, 03 and 04 reads, answer with the last response sent for the same function code, start address and quantity while the fault was not firing. With nothing cached yet, the real response goes out. |
| `swap A B` | In a successful FC 03, 04 or 23 response, exchange the values of registers A and B when both are inside the read range. |
| `set ADDRESS VALUE` | In a successful FC 03, 04 or 23 response, replace the register at ADDRESS by VALUE (0 to 65535) when it is inside the read range. |
| `drop` | Never send the response, like [drop](drop.md). |
| `delay-ms N` | Send the response N ms late (1 to 60000), like [delay](delay.md); added to other delays, capped at 60000. |
| `exception N` | Replace the response with exception N (1 to 11, not 9), like [exception](exception.md). |

**Stale cache.** Each custom fault with a `stale` effect remembers up to 4 responses, replaced oldest first. A response is stored when the request matched the filters and the fault did not fire. A fired `stale` replays the stored response unchanged, so it can lag behind the point values. The cache is cleared when the device restarts.

**With the built-in kinds.** Custom faults are rolled after the built-in ones, so adding one does not change the random pattern of the others for the same [seed](../server/seed.md). A fired built-in `exception` wins over a custom `exception`; `drop` and `delay` from either add up as usual. Edits are made before `corrupt`, which then damages the edited response.

**What custom faults do not change.** Like every fault, effects only change the response: the request is processed normally, writes apply, and the points keep their real values.

**From C and Python.** The same faults can be built in code: `mogbus_custom_fault_t` and `mogbus_device_set_custom_fault()` in C ([library](../../library/library-device.md#custom-faults)), `Device.set_custom_fault()` in Python ([Python](../../python/python-device.md#custom-faults)). `--check=verbose` lists the custom faults of each device.

## Errors

- `name is only valid for kind custom`, and the same for `every`, `fire`, `function-codes`, `address` and `effect`: these keys belong to custom faults only.
- `delay-ms is not valid for kind custom`, and the same for `code` and `mode`: write them as an `(effect ...)`.
- `device already has a custom fault named 'X'`: names are unique per device.
- `a device can have at most 4 custom faults`, `a custom fault can have at most 4 effects`.
- `a custom fault needs at least one effect`.
- `percent cannot be combined with every` and `with schedule`; `every cannot be combined with schedule`; `fire needs (every N)`.
- `fire must be 1 to every-1`, `address range must not be reversed`, `unknown effect 'X'`, `effect swap takes 2 values` and the other value-count and range errors.
- `custom faults are only valid in a device`: remove it from the `(state ...)` of a machine.

## Examples

A flaky sensor gateway that sometimes repeats old readings:

```scheme
(device (unit-id 1)
  (input 0 (static 215))
  (input 1 (static 480))
  (fault (kind custom) (name "stale-temps")
    (percent 30)
    (function-codes 4)
    (effect stale)))
```

Two registers wired in the wrong order, only when read together:

```scheme
(device (unit-id 1)
  (holding 0 (type u16) (static 10))
  (holding 1 (type u16) (static 20))
  (fault (kind custom) (name "swapped-words")
    (function-codes 3)
    (address 0 1)
    (effect swap 0 1)))
```

A device that answers only every third request: two of three are dropped.

```scheme
(device (unit-id 1)
  (holding 0 (static 1))
  (fault (kind custom) (name "answer-every-third")
    (every 3) (fire 2)
    (effect drop)))
```

## See also

- [fault](fault.md)
- [percent](percent.md)
- [schedule](schedule.md)
