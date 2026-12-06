# `elk_link_faults_total`

Reply frames a link fault acted on, by kind.

## Syntax

```text
elk_link_faults_total{kind="drop"}
```

## Valid in

- `counter`
- label `kind` (`delay`, `drop`, `disconnect` or `corrupt`)
- always present, 0 until a [link fault](../../library/library-link-faults.md) fires

## Behaviour

- A link fault is set on a server from code (@ref elk_server_set_link_fault "elk_server_set_link_fault()"), not on a device; this counts the replies it delayed, dropped, replaced by a disconnect or corrupted.
- When several kinds fire for one reply only the one that took effect counts: `disconnect` wins over `drop`, and `drop` over `delay` and `corrupt`.
- The reply still counts in [`elk_frames_total`](elk-frames-total.md) as sent (the link fault acts after the frame hook); [`elk_bytes_total`](elk-bytes-total.md) counts only what was written.
- The faults of devices are counted by [`elk_device_faults_total`](elk-device-faults-total.md).

## Examples

```text
elk_link_faults_total{kind="delay"} 0
elk_link_faults_total{kind="drop"} 3
elk_link_faults_total{kind="disconnect"} 0
elk_link_faults_total{kind="corrupt"} 1
```

## See also

- [Link faults in C](../../library/library-link-faults.md)
- [Metrics](metrics.md)
