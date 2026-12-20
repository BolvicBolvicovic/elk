# Remove an endpoint

Closes an endpoint of the running context.

## Syntax

```text
DELETE /api/endpoints/{name}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- The endpoint closes when the current step of the context ends, so a request that arrives meanwhile on
  another endpoint is still served. Its devices stay in the context.
- **The endpoint that answers the request cannot be removed by it**: the answer is 409. Send the request to
  another endpoint.
- No request body.

## Errors

| Status | When |
|---|---|
| 404 | no endpoint has that name |
| 409 | the endpoint is the one serving this request |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/endpoints/east
```

```json
{"ok":true}
```

## See also

- [Add an endpoint](api-add-endpoint.md)
- [Remove a device](api-remove-device.md)
