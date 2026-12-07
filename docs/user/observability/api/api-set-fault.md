# Set a fault

Sets a fault of one kind on a device, or on the endpoint itself, replacing any fault of that kind.

## Syntax

```text
PUT /api/devices/{unit}/faults/{kind}
PUT /api/endpoint/faults/{kind}
{"percent": N, ...}
```

## Default

`percent` 100

## Valid in

- `(control on)`
- kinds `delay`, `drop`, `error`, `corrupt`, `disconnect`, `restart`, `sensor-disconnect`

## Behaviour

- The fields and rules are those of `(fault ...)` in the config. `percent` (0 to 100) applies to
  every kind. Kind-specific fields:

| Kind | Field |
|---|---|
| `delay` | `delay_ms`, 1 to 60000, required |
| `error` | `code`, one of 1 to 8, 10, 11; optional, Modbus answers 04 without it |
| `corrupt` | `mode`: `pdu`, `register` or `checksum`, default `pdu` |
| `restart` | `delay_ms`, the down time, 0 to 60000, default 0; on the endpoint only |

- `checksum` is refused in `tcp` and `udp`, and `disconnect` outside `tcp`, `rtu-tcp` and
  `ascii-tcp`, as in the config.
- Schedules cannot be set over the API: a PUT always fires by `percent`, and replaces a scheduled
  fault of the same kind from the config.
- Faults set here last until the process exits. A device `restart` fault resets the points and
  schedules but keeps them.
- Custom faults are not set here: see [Clear a fault](api-clear-fault.md) for why `faults/custom` answers 405.

**On the endpoint.**

`PUT /api/endpoint/faults/{kind}` takes the same body and answers the same way, and has the effect of
[fault](../../config/endpoint/fault.md) inside `(endpoint ...)`: the fault acts on the replies of every device of
the endpoint whose HTTP section answers. What differs:

- only `delay`, `drop`, `disconnect`, `corrupt` and `restart` apply; `error` and `sensor-disconnect`
  answer 422. The endpoint `restart` is [another fault](../../config/endpoint/fault-restart.md) than the device one: it takes
  `delay_ms` as the down time (a device restart refuses it with 422), closes every connection and the listener, socket or line for that long
  and leaves the devices as they are;
- `corrupt` flips one byte of the reply, so only `mode` `pdu` (the default) is accepted;
- `disconnect` is refused outside `tcp`, `rtu-tcp` and `ascii-tcp`, and `checksum` does not exist.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown or misplaced field, or a missing required field |
| 404 | the unit or fault kind does not exist (on the endpoint: the kind) |
| 422 | a value is out of range or invalid for this transport |

## Examples

```bash
curl -s -X PUT -d '{"delay_ms":250,"percent":100}' http://127.0.0.1:9102/api/devices/1/faults/delay
curl -s -X PUT -d '{"code":6}' http://127.0.0.1:9102/api/devices/1/faults/error
```

```json
{"ok":true}
```

```bash
curl -s -X PUT -d '{"delay_ms":800,"percent":30}' http://127.0.0.1:9102/api/endpoint/faults/delay
```

## See also

- [Clear a fault](api-clear-fault.md)
- [List faults](api-list-faults.md)
- [Faults on the wire](../../modbus/fault-effects.md)
- [Config reference: faults](../../config/faults/index.md)
- [Config reference: endpoint fault](../../config/endpoint/fault.md)
