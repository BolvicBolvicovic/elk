# `(server (fault ...))`

Damages the replies of a whole server on the wire: late, never sent, cut off or with a flipped byte, whatever device answers.

The form is the same `(fault ...)` as for a device; its position gives the scope. Inside `(device ...)` it is a [device fault](../faults/fault.md), inside `(server ...)` it is a server fault and takes only the four kinds below.

## Syntax

```scheme
(fault
  (kind delay|drop|disconnect|corrupt)
  [(delay-ms N)]                  ; delay only
  [(mode pdu)]                    ; corrupt only, the only value
  [(percent N)]                   ; not allowed together with schedule
  [(schedule (step (after-ms N) (count N)) ...)])
```

## Default

`percent 100`

## Valid in

- `(server ...)`, repeatable, one per kind
- every mode (`disconnect`: `tcp`, `rtu-tcp` and `ascii-tcp` only)

## Behaviour

A server fault belongs to the server (the endpoint that carries the frames), not to a device: it does not look at
the request or at who answered, only at each reply frame about to leave, and acts on the bytes after the
device faults have been applied. The options are those of a device [fault](../faults/fault.md) of the same kind: a
[`percent`](../faults/percent.md) chance per reply, or a [`schedule`](../faults/schedule.md) counted in replies from the
moment the server starts. The dice use the server's [seed](seed.md) on a stream of their own, so adding a server fault never
changes which requests a device fault hits.

| Kind | What happens to a reply |
|---|---|
| `delay` | It is held `delay-ms` (1-60000) longer; it adds to a device [delay](../faults/delay.md). |
| `drop` | It is never written; the connection stays open. |
| `disconnect` | It is never written and the connection is closed. |
| `corrupt` | One byte of the frame (header, PDU or checksum) is flipped. |

`kind` is required and is one of the four above; the other device fault kinds (`exception`, `restart`,
`sensor-disconnect`, `custom`) act on a device. When several kinds fire for the same reply, `disconnect`
wins over `drop`, and `drop` over `delay` and `corrupt`. Every reply a server fault acts on is counted in
[`elk_endpoint_faults_total`](../../observability/metrics/elk-endpoint-faults-total.md). From C and Python the same faults are set at run time, see
[server faults in C](../../library/library-endpoint-faults.md).

## Errors

- `a server fault is one of delay, drop, disconnect or corrupt`: `exception`, `restart`, `sensor-disconnect` and `custom` act on a device; write them in a `(device ...)`.
- `server already has a (fault (kind X) ...); only one is allowed per kind`: a server has at most one fault per kind.
- `(fault (kind disconnect)) is not valid in udp mode (TCP-like transports only)`: only `tcp`, `rtu-tcp` and `ascii-tcp` have connections to close.
- `a server fault corrupts bytes: only (mode pdu) applies`: remove `(mode register)` or `(mode checksum)`.
- `missing required option (delay-ms ...)`: a `delay` needs its duration.
- `delay-ms is only valid for kind delay`: remove `(delay-ms ...)` from the other kinds.
- `percent cannot be combined with schedule`: use one of the two.
- `must be between 0 and 100`: `percent` is a percentage.

## Examples

```scheme
(server (mode tcp) (port 1502) (seed 7)
  (fault (kind delay) (delay-ms 800) (percent 30))   ; 3 replies in 10 arrive 0.8 s late
  (fault (kind drop)                                 ; the first two replies are lost,
    (schedule (step (after-ms 0) (count 2))))        ; then all is well
  (fault (kind corrupt) (percent 5)))                ; 1 reply in 20 carries a flipped byte
(device (unit-id 1) (holding 0 (static 1)))
```

## See also

- [fault](../faults/fault.md)
- [seed](seed.md)
- [Server faults in C](../../library/library-endpoint-faults.md)
- [Set a fault](../../observability/api/api-set-fault.md) over HTTP, on `/api/endpoint/faults`
