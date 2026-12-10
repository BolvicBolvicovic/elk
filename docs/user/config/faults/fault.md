# `(device (fault ...))`

Injects a failure into the responses of a device: a delay, a drop, an exception, corruption, a disconnect, a restart or a sensor outage.

## Syntax

```scheme
(fault
  (kind delay|drop|error|corrupt|disconnect|restart|sensor-disconnect)  ; or custom, see custom.md
  [(delay-ms N)]                  ; delay only
  [(code N)]                      ; error only
  [(mode pdu|register|checksum)]  ; corrupt only, default pdu
  [(percent N)]                   ; not allowed together with schedule
  [(schedule (step (after-ms N) (count N)) ...)])
```

## Default

`percent 100`

## Valid in

- `(device ...)`
- `(endpoint ...)`: an [endpoint fault](../endpoint/fault.md), kinds `delay`, `drop`, `disconnect`, `corrupt` and `restart` only (the `restart` of an endpoint is a different fault, see [restart](../endpoint/fault-restart.md))
- `(state ...)` of a [machine](../machines/state-fault.md)

## Behaviour

A device can have several faults. `(fault ...)` is repeatable, but **only one definition per kind** is
allowed (except `custom`, up to 4 named ones): a second `(fault (kind X) ...)` for the same kind is rejected at config load. A fault fires
either by its [`percent`](percent.md) chance or by its [`schedule`](schedule.md); the two are mutually
exclusive.

| Kind | Effect |
|---|---|
| [`delay`](delay.md) | Send the response late. |
| [`drop`](drop.md) | Never send the response. |
| [`error`](error.md) | Replace the response with a protocol error (Modbus: an exception, default 04). |
| [`corrupt`](corrupt.md) | Corrupt the response in the selected `mode`. |
| [`disconnect`](disconnect.md) | Drop the response and close the client connection (TCP-like transports only). |
| [`restart`](restart.md) | Restart the device after the response is built. |
| [`sensor-disconnect`](sensor-disconnect.md) | Replace successful FC 02 and FC 04 reads with exception 04. |
| [`custom`](custom.md) | Run your own statements before the request is processed. |

`delay-ms` is accepted only for `delay`, `code` only for `error` and `mode` only for `corrupt`;
`delay`, `drop`, `error`, `restart` and `sensor-disconnect` are valid in every mode.

**How faults combine.** Fault kinds combine: a fired error replaces the response; `pdu` or
`checksum` corruption then still applies to that injected exception, while `register` corruption leaves
non-register response shapes unchanged. `drop` (including `disconnect`) suppresses the response the
other kinds produced. A `sensor-disconnect` read also yields to a fired generic `error` code.

**What faults do not change.** The built-in faults do not change how the request itself is processed (only the [custom fault handlers](../../library/library-device.md#custom-faults) of a program run before it and may change device values): writes apply,
and counters and ramp timing update before the response is built. `delay`, `drop`, `error`,
`corrupt` and `disconnect` then alter only that response. `restart` additionally resets device state,
and `sensor-disconnect` changes successful sensor reads by design. An exception replaces the response
with `[FC|0x80][code]`. A sent injected exception is counted like a real exception and not as a
successful completion for the 0x0B event counter; a suppressed injected exception counts only as no response. Real exceptions
keep their accounting even when dropped, and busy/NAK counts use the injected code before any corrupt
flip.

Use [`(seed N)`](../endpoint/seed.md) in `(endpoint ...)` to repeat the exact same pattern of
`percent`-based faults on every run. Schedules are deterministic and do not use the random dice.

The same form inside `(endpoint ...)` is an [endpoint fault](../endpoint/fault.md): it damages every reply of the server,
whatever device answers, and takes only the kinds `delay`, `drop`, `disconnect`, `corrupt` and `restart`.

## Errors

- `only one is allowed per kind`: a fault kind may be defined only once per device or per state; combine different kinds instead.
- `code is only valid for kind error`: remove `(code ...)` from other fault kinds.
- `delay-ms is only valid for kind delay and restart`: remove `(delay-ms ...)` from other fault kinds.
- `mode is only valid for kind corrupt`: remove `(mode ...)` from other fault kinds.

## Examples

```scheme
(device "device-1" (id (modbus 1))
  (point "holding-1" (id (modbus (holding 0))) readable writable (static 1))
  (fault (kind delay) (delay-ms 1500) (percent 30))   ; 3 in 10 answers arrive 1.5 s late
  (fault (kind drop) (percent 20))                    ; 1 in 5 answers never arrives
  (fault (kind error) (code 4) (percent 100))     ; every answer becomes exception 04
  (fault (kind corrupt) (mode register) (percent 50)) ; half of the register reads carry a wrong value
  (fault (kind sensor-disconnect)                     ; sensor reads fail during 600 requests
    (schedule (step (after-ms 5000) (count 600))))    ; after 5 s, then recover
  (fault (kind restart)                               ; one restart on the first request after 60 s
    (schedule (step (after-ms 60000) (count 1)))))
```

## See also

- [custom](custom.md)
- [percent](percent.md)
- [schedule](schedule.md)
- [Modbus support](../../modbus/modbus-overview.md)
