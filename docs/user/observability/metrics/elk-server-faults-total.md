# `elk_server_faults_total`

Reply frames a server fault acted on, by kind.

## Syntax

```text
elk_server_faults_total{kind="drop"}
```

## Valid in

- `counter`
- label `kind` (`delay`, `drop`, `disconnect` or `corrupt`)
- always present, 0 until a [server fault](../../library/library-server-faults.md) fires

## Behaviour

- A server fault is set from code (@ref elk_set_fault "elk_set_fault()"), not on a device; this counts the replies it delayed, dropped, replaced by a disconnect or corrupted.
- When several kinds fire for one reply only the one that took effect counts: `disconnect` wins over `drop`, and `drop` over `delay` and `corrupt`.
- The reply still counts in [`elk_frames_total`](elk-frames-total.md) as sent (the server fault acts after the frame hook); [`elk_bytes_total`](elk-bytes-total.md) counts only what was written.
- The faults of devices are counted by [`elk_device_faults_total`](elk-device-faults-total.md).

## Examples

```text
elk_server_faults_total{kind="delay"} 0
elk_server_faults_total{kind="drop"} 3
elk_server_faults_total{kind="disconnect"} 0
elk_server_faults_total{kind="corrupt"} 1
```

## See also

- [Server faults in C](../../library/library-server-faults.md)
- [Metrics](metrics.md)
- [`elk_device_faults_total`](elk-device-faults-total.md)
