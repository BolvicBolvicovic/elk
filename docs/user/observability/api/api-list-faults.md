# List faults

Lists the faults that are set on a device.

## Syntax

```text
GET /api/devices/{unit}/faults
```

## Valid in

- `(control on)`

## Behaviour

- Returns the faults of the device itself, one object per kind with `kind`, `percent`, `scheduled`
  and the kind's own fields (`delay_ms`, `code`, `mode`).
- Custom faults are listed in a separate `custom` array, present only when the device has any:
  `name`, `percent`, `every`, `fire`, `scheduled`, `function_codes`, `address_first` and
  `address_last` (only with an address range) and `effects`, the same string a
  [custom fault PUT](api-set-custom-fault.md) takes.
- Faults that a machine state adds are not listed.

## Errors

| Status | When |
|---|---|
| 404 | the unit does not exist |

## Examples

```bash
curl -s http://127.0.0.1:9102/api/devices/1/faults
```

```json
{"faults":[{"kind":"delay","percent":100,"scheduled":false,"delay_ms":250}]}
```

## See also

- [Set a fault](api-set-fault.md)
- [Clear a fault](api-clear-fault.md)
- [Set or clear a custom fault](api-set-custom-fault.md)
