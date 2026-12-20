# Remove a function

Removes a user-defined function code from a device.

## Syntax

```text
DELETE /api/devices/{unit}/functions/{name}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- A client that sends the code gets Modbus exception 01 again. The functions after it keep their order.
- It works on the functions of a config as well as on those added over HTTP. No request body.

## Errors

| Status | When |
|---|---|
| 404 | no device has that unit id |
| 422 | the device has no function of that name |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/functions/hello
```

```json
{"ok":true}
```

## See also

- [Add a function](api-add-function.md)
- [List functions](api-list-functions.md)
