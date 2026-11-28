# `mogbus_remote_up`

1 while the last request to a remote PLC got a reply, 0 otherwise.

## Syntax

```text
mogbus_remote_up{remote="plc"}
```

## Valid in

- `gauge`
- per [remote](../../config/remote/index.md); absent when the context has none

## Behaviour

- The same value as [`remote-ok?`](../../config/remote/remote-ok.md): 0 before the first request and after a
  timeout or a connection error, 1 after a reply (a Modbus exception reply counts).

## Examples

```text
mogbus_remote_up{remote="plc"} 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
- [`mogbus_remote_reply_age_seconds`](mogbus-remote-reply-age-seconds.md)
