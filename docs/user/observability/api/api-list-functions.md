# List functions

Lists the user-defined function codes of a device.

## Syntax

```text
GET /api/devices/{unit}/functions
```

## Valid in

- `(control on)`; any device of the context, served by the endpoint that answers or not

## Behaviour

- Each entry has `name`, `code` (the Modbus function code), `cases` (how many `(on ...)` cases it has)
  and `callback` (`true` for a function a host callback answers, which this API cannot add).
- No request body.

## Errors

| Status | When |
|---|---|
| 404 | no device has that unit id |

## Examples

```bash
curl -s http://127.0.0.1:9102/api/devices/1/functions
```

```json
{"functions":[{"name":"hello","code":65,"cases":1,"callback":false}]}
```

## See also

- [Add a function](api-add-function.md)
- [Remove a function](api-remove-function.md)
