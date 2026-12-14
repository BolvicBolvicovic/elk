# List remotes

Lists the remote PLCs of the context with their state and counters.

## Syntax

```text
GET /api/remotes
```

## Valid in

- `(control on)`

## Behaviour

- Returns one object per [remote](../../config/remote/index.md): `name`, `state` (`starting`, `up` or `down`, as in [supervision](../../explanation/supervision.md)), `ok`, `age_ms` (null before the
  first reply), `sent`, `ok_replies`, `failed`, `dropped`, `queued` and `last_error` (empty when the last
  request did not fail). The fields mean what they do in
  [`elk_remote_requests_total`](../metrics/elk-remote-requests-total.md) and
  [`remote-ok?`](../../config/remote/remote-ok.md).
- An empty array when the context has no remote. No request body.

## Errors

| Status | When |
|---|---|
| 404 | the control API is off |
| 405 | the method is not GET |

## Examples

```bash
curl -s http://127.0.0.1:9102/api/remotes
```

```json
[{"name":"plc","state":"up","ok":true,"age_ms":349,"sent":2,"ok_replies":2,"failed":0,"dropped":0,"queued":0,"last_error":""}]
```

## See also

- [Runtime control API](control-api.md)
- [List devices](api-list-devices.md)
