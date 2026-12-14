# `elk_endpoint_state`

The [state](../../explanation/supervision.md#the-four-states) each endpoint of the context is in, one line per state.

## Syntax

```text
elk_endpoint_state{endpoint="front",state="up"}
```

## Valid in

- `gauge`
- per endpoint of the context and state (`starting`, `up`, `down`, `stopped`); present on the `/metrics` of every endpoint that has an HTTP endpoint

## Behaviour

- Exactly one line per endpoint is 1, the others are 0, so `elk_endpoint_state{state="down"} == 1` alerts on an endpoint
  held closed by a [restart fault](../../config/endpoint/fault-restart.md).
- The list covers all endpoints of the context, so the `/metrics` of one endpoint shows the others too. An endpoint
  that is itself down serves no `/metrics`, so read it from another one.
- A change shorter than one step of the context can be missed.

## Examples

```text
elk_endpoint_state{endpoint="front",state="up"} 1
elk_endpoint_state{endpoint="back",state="stopped"} 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
- [`elk_remote_state`](elk-remote-state.md)
