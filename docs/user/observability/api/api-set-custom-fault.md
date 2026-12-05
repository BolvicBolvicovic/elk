# Set or clear a custom fault

Sets or removes a [custom fault](../../config/faults/custom.md) of a device by name.

## Syntax

```text
PUT    /api/devices/{unit}/faults/custom/{name}
{"effects": "EFFECT; EFFECT ...", ...}

DELETE /api/devices/{unit}/faults/custom/{name}
```

## Default

`percent` 100, every function code, every address.

## Valid in

- `(control on)`

## Behaviour

- A PUT with a name the device already has replaces that fault and restarts its trigger progress;
  a new name adds one, up to 4 per device. Faults configured in the file can be replaced and
  deleted the same way.
- Fields, with the rules of `(fault (kind custom))`:

| Field | Meaning |
|---|---|
| `effects` | required string of 1 to 4 effects separated by `;`: `stale`, `swap A B`, `set ADDRESS VALUE`, `drop`, `delay-ms N`, `exception N` |
| `percent` | 0 to 100, the default trigger |
| `every`, `fire` | `every` 2 to 65535 and `fire` 1 to `every` - 1 (default 1), instead of `percent` |
| `function_codes` | array of up to 8 function codes, 1 to 127 |
| `address_first`, `address_last` | inclusive address range, both or neither |

- `schedule` cannot be set over the API, as for the built-in kinds.
- The stale cache, if the fault has a `stale` effect, is allocated once when the fault is
  installed; requests never allocate.
- Faults set here last until the process exits.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown or misplaced field, a missing `effects`, or an `effects` string that does not parse |
| 404 | the unit does not exist, or `DELETE` of a name that is not set |
| 405 | a method other than `PUT` and `DELETE` |
| 422 | a value is out of range, the name is invalid, two triggers are given, or the device already has 4 other custom faults |

## Examples

```bash
curl -s -X PUT -d '{"every":3,"fire":1,"function_codes":[3,4],"effects":"stale; delay-ms 200"}' \
  http://127.0.0.1:9102/api/devices/1/faults/custom/stale-temps
curl -s -X DELETE http://127.0.0.1:9102/api/devices/1/faults/custom/stale-temps
```

```json
{"ok":true}
```

## See also

- [List faults](api-list-faults.md)
- [Config reference: custom faults](../../config/faults/custom.md)
