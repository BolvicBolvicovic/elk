# `elk_remote_requests_total`

Requests to a remote PLC, by outcome.

## Syntax

```text
elk_remote_requests_total{remote="plc",result="sent"}
```

## Valid in

- `counter`
- per [remote](../../config/remote/index.md) and result: `sent`, `ok`, `failed`, `dropped`

## Behaviour

- `sent` counts requests that were started, `ok` those answered without an exception, `failed` those that
  timed out (after the retries), hit a connection error, got a malformed reply or an exception, and
  `dropped` those refused because the queue of 16 was full. Requests still queued or in flight are in none of
  the last three yet.

## Examples

```text
elk_remote_requests_total{remote="plc",result="sent"} 12
elk_remote_requests_total{remote="plc",result="ok"} 11
elk_remote_requests_total{remote="plc",result="failed"} 1
elk_remote_requests_total{remote="plc",result="dropped"} 0
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
- [`elk_remote_up`](elk-remote-up.md)
