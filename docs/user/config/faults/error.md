# `(fault (kind error))`

Replaces the response with an error of the protocol the endpoint speaks; over MQTT it suppresses the
publish. Under Modbus that is an exception response.

## Syntax

```scheme
(fault (kind error) [(code N)] [(percent N)])
```

## Default

`percent 100`

## Valid in

- `(device ...)`
- every mode

## Behaviour

`code` is optional and means what the protocol of the endpoint says:

| Protocol | Answer |
|----------|--------|
| Modbus (every mode) | An exception response with code N: one of 1-8, 10 or 11 (decimal); 9 is reserved. Without `code`: exception 04 (Server Device Failure). |
| MQTT | The publish is suppressed. MQTT 3.1.1 has no per-message error, so `code` has no meaning here. |

Under Modbus the response becomes `[FC|0x80][code]`. The request is still processed normally. A fired
error wins over a [`sensor-disconnect`](sensor-disconnect.md) read. It is how a client sees the codes
`04`, `05`, `06`, `07`, `08` and `0A` that the simulator never produces by itself; see
[Modbus support](../../modbus/modbus-overview.md). Over MQTT the affected publish is dropped and
counted, like [`drop`](drop.md); see [MQTT publication](../remote/mqtt.md).

## Errors

- `expected one of: delay, drop, error, ...`: the old kind name `exception` is not accepted; use `error`.
- `code is only valid for kind error`: remove `(code ...)` from other fault kinds.
- `code 9 is reserved`: use one of 1-8, 10 or 11.

## Examples

```scheme
(device "device-1" (id (modbus 1)) (point "holding-1" (id (modbus (holding 0))) readable writable (static 1))
  (fault (kind error) (code 6) (percent 100)))   ; server busy

(device "device-2" (id (modbus 2)) (point "holding-2" (id (modbus (holding 0))) readable writable (static 1))
  (fault (kind error) (percent 100)))            ; no code: exception 04
```

Read it from a client:

```bash
./tools/modbus_probe.py holding 0 1   # exception 0x06
```

## See also

- [sensor-disconnect](sensor-disconnect.md)
- [fault](fault.md)
