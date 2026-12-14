# `elk_remote_state`

The [state](../../explanation/supervision.md#the-four-states) a remote is in, one line per state.

## Syntax

```text
elk_remote_state{remote="plc",state="up"}
```

## Valid in

- `gauge`
- per [remote](../../config/remote/index.md) and state (`starting`, `up`, `down`); absent when the context has none

## Behaviour

- Exactly one line per remote is 1, the others are 0, so `elk_remote_state{state="down"} == 1` alerts on a broken link.
- `starting` until the remote is asked something; `up` after a reply; `down` after a failed request.
- `elk_remote_up` is 1 only in `up`, and 0 in both `starting` and `down`.

## Examples

```text
elk_remote_state{remote="plc",state="starting"} 0
elk_remote_state{remote="plc",state="up"} 1
elk_remote_state{remote="plc",state="down"} 0
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
- [`elk_remote_up`](elk-remote-up.md)
