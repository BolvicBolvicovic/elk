# List faults

Lists the faults that are set on a device, or on the endpoint itself.

## Syntax

```text
GET /api/devices/{unit}/faults
GET /api/endpoint/faults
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

**On the endpoint.**

(the one whose `(http ...)` answers), which act on the replies of every device it serves. The answer has the shape of a
device's, with these differences:

- only the kinds an endpoint accepts are listed (`delay`, `drop`, `disconnect`, `corrupt`), and `corrupt`
  always has `mode` `pdu`;
- each entry also has `fired`, the number of replies the fault acted on since the endpoint started;
- there is no `custom` array: custom faults belong to a device.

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

With an endpoint fault:

```bash
curl -s http://127.0.0.1:9102/api/endpoint/faults
```

```json
{"faults":[{"kind":"delay","percent":40,"scheduled":false,"delay_ms":250,"fired":12}]}
```

A `restart` lists its down time as `delay_ms`, and also `down` (true while the endpoint is down after a restart) and `reopen_failures` (attempts to open the listener or socket again that failed):

```json
{"faults":[{"kind":"restart","percent":100,"scheduled":false,"delay_ms":250,"down":false,"reopen_failures":0,"fired":1}]}
```

## See also

- [Set a fault](api-set-fault.md)
- [Clear a fault](api-clear-fault.md)
