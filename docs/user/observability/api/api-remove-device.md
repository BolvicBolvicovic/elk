# Remove a device

Removes a device from the running context, or takes it off an endpoint.

## Syntax

```text
DELETE /api/devices/{unit}
DELETE /api/devices/{unit}/endpoints/{name}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- `DELETE /api/devices/{unit}` forgets the device and its memory is reused by the next one added.
- A device that an open endpoint serves **cannot be removed**, because the endpoint keeps pointing at
  it: the answer is 422, so a request cannot remove what answers it. Remove the endpoint first (a
  library call), or remove a device that no open endpoint serves.
- `DELETE .../endpoints/{name}` takes the device off the endpoint name (the assignment only; a running
  endpoint goes on serving it until it is reopened).
- No request body.

## Errors

| Status | When |
|---|---|
| 404 | no device has that unit id |
| 405 | the server has no context behind it, or the method does not suit the path |
| 422 | an open endpoint serves the device, or it is not assigned to that endpoint |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/devices/20
```

```json
{"ok":true}
```

## See also

- [Add a device](api-add-device.md)
