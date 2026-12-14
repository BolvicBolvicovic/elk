# List endpoints

Lists the endpoints of the context with their [state](../../explanation/supervision.md#the-four-states).

## Syntax

```text
GET /api/endpoints
```

## Valid in

- `(control on)`

## Behaviour

- Returns one object per endpoint of the context, not only the one that serves the request: `name` (its id), `state`
  (`starting`, `up`, `down` or `stopped`), `since_ms` (time in that state), `changes` (state changes so far) and `detail`
  (why it is down or stopped, empty when up). They mean what they do in `elk_health_t`.
- An endpoint closed by a [restart fault](../../config/endpoint/fault-restart.md) is `down` until it reopens; the
  endpoint that serves this request is up while it answers, so ask another one to see it.
- An empty array when the context has no endpoint. No request body.

## Errors

| Status | When |
|---|---|
| 404 | the control API is off |
| 405 | the method is not GET |

## Examples

```bash
curl -s http://127.0.0.1:9102/api/endpoints
```

```json
[{"name":"front","state":"up","since_ms":4210,"changes":1,"detail":""},{"name":"back","state":"stopped","since_ms":930,"changes":2,"detail":"stopped"}]
```

## See also

- [Runtime control API](control-api.md)
- [List remotes](api-list-remotes.md)
- [`elk_endpoint_state`](../metrics/elk-endpoint-state.md)
