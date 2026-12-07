# `elk_frames_total`

Transport frames, by direction.

## Syntax

```text
elk_frames_total{direction="received"}
```

## Valid in

- `counter`
- label `direction` (`received` or `sent`)
- always present

## Behaviour

- Counts every frame the transport hands to the server (`received`) and every reply frame it sends (`sent`), in all modes.
- A received frame counts before it is validated, so malformed frames count here and in [`elk_frames_rejected_total`](elk-frames-rejected-total.md) when they are rejected.
- A frame the [frame hook](../../library/library-hooks.md) drops is not counted as sent; a received frame counts even when the hook drops it.
- A reply is counted when it is queued, so a delayed reply counts before it is on the wire. An [endpoint fault](../../library/library-endpoint-faults.md) acts after that: a reply it drops still counts as sent here (see [`elk_endpoint_faults_total`](elk-endpoint-faults-total.md)).

## Examples

```text
elk_frames_total{direction="received"} 12
elk_frames_total{direction="sent"} 12
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
