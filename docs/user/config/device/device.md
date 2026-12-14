# `(device ...)`

Declares one simulated Modbus device with its own addresses, points and behaviour.

## Syntax

```scheme
(device "NAME"
  (id (modbus N))
  [(note "Text")]
  [points, faults, machines and the entries of this area] ...)
```

## Default

none: a file needs at least one device.

## Valid in

- top level, repeatable

## Behaviour

The name is a string right after `device`: lowercase letters, digits and `-`, up to 63 characters. It
is required, must be unique in the file and names the device in logs and `--check`.

Unit ids must be unique among the devices of an endpoint. The device holds named points
([points](../points/point.md)), optionally mapped into the four Modbus tables, plus optional
[faults](../faults/fault.md), [machines](../machines/machine.md) and the data answered by the less
common function codes.

| Entry | What it does |
|---|---|
| [`(id (modbus N))`](id.md) | Modbus unit id (slave address), optional MQTT prefix; a device with no id only simulates |
| [`(any-unit on)`](any-unit.md) | Also answer every unit id no other device has |
| [`(note "Text")`](note.md) | A comment kept for humans |
| [`(exception-status N)`](exception-status.md) | Byte returned by FC 07 |
| [`(server-id N)`](server-id.md), [`(run-indicator N)`](run-indicator.md), [`(server-id-additional-data "HEX")`](server-id-additional-data.md) | 0x11 Report Server ID |
| [`(com-status N)`](com-status.md), [`(com-event N)`](com-event.md) | 0x0B and 0x0C |
| [`(vendor-name ...)` and the other identification objects](identification.md) | 0x2B / MEI 0x0E |
| [`(device-id-object ID "Text")`](device-id-object.md) | Extended identification objects |
| [`(canopen-object ...)`](canopen-object.md) | 0x2B / MEI 0x0D SDO data |
| [`(file ...)`](file.md) | 0x14/0x15 file records |
| [`(fifo ...)`](fifo.md) | 0x18 FIFO queues |
| [`(function ...)`](function.md) | Named entry points, such as user-defined function codes |
| [`(gateway "REMOTE")`](gateway.md) | Forward every request of the device to a remote PLC |

## Errors

- `the name is missing; write it as a string right after (device`: every device needs a name.
- `device 'NAME': the name is already used by the device on line N`: two devices have the same name.

## Examples

```scheme
(device "power-meter"
  (id (modbus 1))
  (point "voltage" (id (modbus (holding 0))) readable writable (type u16) (static 230)))
```

## See also

- [id](id.md)
- [any-unit](any-unit.md)
- [points](../points/point.md)
