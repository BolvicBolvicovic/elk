# Add a device

Adds an empty device to the running context, and assigns it to an endpoint by name.

## Syntax

```text
POST /api/devices
{"unit": N, "name": "TEXT"}

PUT /api/devices/{unit}/endpoints/{name}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config (every context)

## Behaviour

- `unit` is the Modbus unit id, 0 to 255, and is required. `name` is optional (1 to 63 lowercase
  letters, digits or `-`); without it the device is called `unit-N`.
- The device starts with no points. Add them with [Add a point](api-add-point.md).
- `PUT .../endpoints/{name}` assigns the device to the endpoint of that name, like
  `elk_device_add_endpoint()`. **A running endpoint serves the devices it had when it opened.** A device
  added or assigned now is served by an endpoint opened (or restarted) afterwards, and every other
  call of this API still works on it only through the endpoints that serve it.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown field, a missing `unit`, or a unit over 255 |
| 404 | `PUT` for a unit no device has |
| 405 | the server has no context behind it (a bare endpoint), or the method does not suit the path |
| 409 | a device already has that unit id |
| 422 | the context refuses: a name that is taken or not valid, too many devices (16), or a unit id another device of that endpoint already answers |

## Examples

```bash
curl -s -X POST -d '{"unit":20,"name":"pump"}' http://127.0.0.1:9102/api/devices
curl -s -X PUT http://127.0.0.1:9102/api/devices/20/endpoints/main
```

```json
{"ok":true}
```

## See also

- [Remove a device](api-remove-device.md)
- [Add an endpoint](api-add-endpoint.md)
- [List devices](api-list-devices.md)
