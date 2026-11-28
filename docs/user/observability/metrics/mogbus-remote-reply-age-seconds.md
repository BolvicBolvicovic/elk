# `mogbus_remote_reply_age_seconds`

Seconds since a remote PLC last answered.

## Syntax

```text
mogbus_remote_reply_age_seconds{remote="plc"}
```

## Valid in

- `gauge`
- per [remote](../../config/remote/index.md) that has answered at least once

## Behaviour

- The series is absent until the first reply. The same time as
  [`remote-age-ms`](../../config/remote/remote-age-ms.md), in seconds, read when the endpoint is scraped.

## Examples

```text
mogbus_remote_reply_age_seconds{remote="plc"} 0.365
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
- [`mogbus_remote_up`](mogbus-remote-up.md)
