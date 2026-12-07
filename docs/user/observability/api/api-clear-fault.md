# Clear a fault

Removes the fault of one kind, or one custom fault by name, from a device, or the fault of one kind from the endpoint itself.

## Syntax

```text
DELETE /api/devices/{unit}/faults/{kind}
DELETE /api/devices/{unit}/faults/custom/{name}
DELETE /api/endpoint/faults/{kind}
```

## Valid in

- `(control on)`

## Behaviour

- Removes a fault set over the API or configured in the file.
- Answers 404 when no fault of that kind is set.
- `custom/{name}` removes the [custom fault](../../config/faults/custom.md) of that name, whether it came from
  the config or the library, and answers 404 `fault is not set` when the device has none of that name.
  Its trigger progress goes with it. Custom faults cannot be created or changed over HTTP, because
  a handler cannot be sent: `PUT` or `POST` on `faults/custom` answers 405.

- `DELETE /api/endpoint/faults/{kind}` removes a [endpoint fault](../../config/endpoint/fault.md) set over the API,
  the library or the config, and answers 404 `fault is not set` when none of that kind is set, which includes
  the kinds an endpoint cannot have (`exception`, `restart`, `sensor-disconnect`). There are no custom faults
  on the endpoint.

## Errors

| Status | When |
|---|---|
| 404 | the unit or kind does not exist, or the fault is not set |
| 405 | a method other than `DELETE` on `faults/custom`, or a `DELETE` without a name |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/faults/delay
```

```json
{"ok":true}
```

```json
{"error":"fault is not set"}
```

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/faults/custom/decouple
```

## See also

- [Set a fault](api-set-fault.md)
- [List faults](api-list-faults.md)
