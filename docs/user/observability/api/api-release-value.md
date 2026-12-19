# Release a value

Lets go of a point that a [value write](api-set-value.md) holds: the point goes back to its configured
behaviour.

## Syntax

```text
DELETE /api/devices/{unit}/{space}/{address}/value
```

## Valid in

- `(control on)`
- all four tables

## Behaviour

- The point whose first address is `address` returns to its configured behaviour: its initial value, a
  ramp, a sine and so on. A machine that drives the point keeps driving it.
- Modbus writes to the point work again.
- `GET /api/devices/{unit}/{space}` lists a held point with `"pinned":true`.
- A device restart releases every point the same way.
- No request body.

## Errors

| Status | When |
|---|---|
| 404 | the device is unknown, or no point starts at the address |
| 422 | the point is not held by a value write |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/holding/10/value
```

```json
{"ok":true}
```

## See also

- [Set a decoded value](api-set-value.md)
- [List points](api-list-points.md)
