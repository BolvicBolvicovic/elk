# Remove a point

Removes a point from a device of the running context.

## Syntax

```text
DELETE /api/devices/{unit}/points/{name}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- The addresses of the point are free again and clients get Modbus exception 02 for them. The other points
  keep their order.
- Refused for a point that a machine drives, for a device that has machines or point actions (they name
  points by address), and for a point another point's lag follows.
- No request body.

## Errors

| Status | When |
|---|---|
| 404 | no device has that unit id |
| 405 | the server has no context behind it, or the method does not suit the path |
| 422 | no point has that name, or one of the refusals above |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/points/temp
```

```json
{"ok":true}
```

## See also

- [Add a point](api-add-point.md)
- [List points](api-list-points.md)
