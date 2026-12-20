# Add a point

Adds a static point to a device of the running context.

## Syntax

```text
POST /api/devices/{unit}/points
{"name": "TEXT", "type": "TYPE", "space": "SPACE", "address": N, "value": N, "unit": "TEXT", "min": N, "max": N}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config
- the device may be any device of the context, served by the endpoint that answers or not

## Behaviour

- `name` and `type` are required. `name` is 1 to 63 lowercase letters, digits or `-`, unique on the
  device. `type` is `u16`, `s16`, `u32`, `s32`, `float32`, `u64`, `s64`, `float64` or `bit`.
- `space` (`coil`, `discrete`, `input` or `holding`) and `address` go together; without them the point is
  unmapped and only the host sees it by name. `bit` goes with `coil` and `discrete` only.
- `value` is the start value (default 0). `min` and `max` go together and make it a ranged point.
  `unit` is the unit text (up to 15 bytes).
- **Static points only.** Ramps, sines, lags, strings, machines and actions need the library or a
  config.
- The request body is a flat object of at most 1024 bytes.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown field, a missing `name` or `type`, an unknown type or space, or `space` without `address` or `min` without `max` |
| 404 | no device has that unit id |
| 422 | the device refuses: a name that is taken or not valid, an address that overlaps another point or does not fit, a type that does not suit the space, a value outside the range |

## Examples

```bash
curl -s -X POST -d '{"name":"temp","type":"float32","space":"holding","address":2,"value":21.5,"unit":"degC"}' \
  http://127.0.0.1:9102/api/devices/1/points
```

```json
{"ok":true}
```

## See also

- [Remove a point](api-remove-point.md)
- [List points](api-list-points.md)
- [Add a device](api-add-device.md)
