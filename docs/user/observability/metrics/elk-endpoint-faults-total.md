# `elk_endpoint_faults_total`

Reply frames an endpoint fault acted on, by kind.

## Syntax

```text
elk_endpoint_faults_total{kind="drop"}
```

## Valid in

- `counter`
- label `kind` (`delay`, `drop`, `disconnect`, `corrupt` or `restart`)
- always present, 0 until an [endpoint fault](../../library/library-endpoint-faults.md) fires

## Behaviour

- A endpoint fault is set from code (@ref elk_endpoint_set_fault "elk_endpoint_set_fault()"), not on a device; this counts the replies it delayed, dropped, replaced by a disconnect or corrupted, and the restarts of the endpoint.
- When several kinds fire for one reply only the one that took effect counts: `restart` wins over `disconnect`, `disconnect` over `drop`, and `drop` over `delay` and `corrupt`.
- The reply still counts in [`elk_frames_total`](elk-frames-total.md) as sent (the endpoint fault acts after the frame hook); [`elk_bytes_total`](elk-bytes-total.md) counts only what was written.
- The faults of devices are counted by [`elk_device_faults_total`](elk-device-faults-total.md).

## Examples

```text
elk_endpoint_faults_total{kind="delay"} 0
elk_endpoint_faults_total{kind="drop"} 3
elk_endpoint_faults_total{kind="disconnect"} 0
elk_endpoint_faults_total{kind="corrupt"} 1
elk_endpoint_faults_total{kind="restart"} 0
```

## See also

- [Endpoint faults in C](../../library/library-endpoint-faults.md)
- [Metrics](metrics.md)
- [`elk_device_faults_total`](elk-device-faults-total.md)
