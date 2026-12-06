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
- Faults that a machine state adds are not listed.
- `custom` lists the [custom faults](../../config/faults/custom.md) of the device in install order, from
  the config or the library, as an array that is empty when there are none. Each entry has:

| Field | Meaning |
|---|---|
| `name` | the fault's name |
| `target` | `{"kind":"device"}`, or `{"kind":"point","space":"holding","address":10}` |
| `trigger` | `percent` (with `percent`), `every` (with `every` and `fire`) or `schedule` (with `schedule`, an array of `{"after_ms":N,"count":N}`) |
| `function_codes` | the function codes it matches, an empty array for all |
| `address_first`, `address_last` | the address filter, only when the fault has one |

- The listing says nothing about the handler. A custom fault is cleared by name
  ([Clear a fault](api-clear-fault.md)); it cannot be created or changed over HTTP.

## Errors

| Status | When |
|---|---|
| 404 | the unit does not exist |

## Examples

```bash
curl -s http://127.0.0.1:9102/api/devices/1/faults
```

```json
{"faults":[{"kind":"delay","percent":100,"scheduled":false,"delay_ms":250}],"custom":[]}
```

With a custom fault on holding 10 that fires on 2 of every 4 reads:

```json
{"faults":[],"custom":[{"name":"decouple","target":{"kind":"point","space":"holding","address":10},"trigger":"every","every":4,"fire":2,"function_codes":[3]}]}
```

## See also

- [Set a fault](api-set-fault.md)
- [Clear a fault](api-clear-fault.md)
