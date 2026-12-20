# Modbus objects

Adds or removes the Modbus-only objects of a device: FIFO queues, file records and CANopen objects.

## Syntax

```text
PUT    /api/devices/{unit}/modbus/fifo/{address}
PUT    /api/devices/{unit}/modbus/files/{file}/{record}
PUT    /api/devices/{unit}/modbus/canopen/{node}/{index}/{subindex}
{"values": [N, ...]}

DELETE /api/devices/{unit}/modbus/fifo/{address}
DELETE /api/devices/{unit}/modbus/files/{file}/{record}
DELETE /api/devices/{unit}/modbus/canopen/{node}/{index}/{subindex}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config
- any device of the context, served by the endpoint that answers or not

## Behaviour

- `PUT` adds the object (201) and fails when it exists; `DELETE` removes it.
- A **FIFO** at `address` (0 to 65535) holds up to 31 values (0 to 65535), read by clients with FC 18.
  `values` may be empty. A device has at most 16.
- **File records** of `file` (1 to 65535) start at `record` (0 to 9999) and have 1 to 126 values
  (0 to 65535); `record + count - 1` is at most 9999. `DELETE` removes the range that starts at `record`.
  Clients read them with FC 14 and write them with FC 15.
- A **CANopen object** of `node` (1 to 127), `index` (0 to 65535) and `subindex` (0 to 255) has 1 to 238
  `values`, each a byte (0 to 255), served by FC 2B/0D. Its size is fixed.
- The body is `{"values": [...]}` and at most 1024 bytes; `DELETE` has none.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, a field other than `values`, too many values, a value or an id out of range |
| 404 | no device has that unit id, or the path is not one of the three |
| 422 | the device refuses: the object exists already (or does not, for `DELETE`), records overlap, or the device holds the most of that kind |

## Examples

```bash
curl -s -X PUT -d '{"values":[1,2,3]}' http://127.0.0.1:9102/api/devices/1/modbus/fifo/16
```

```json
{"ok":true}
```

## See also

- [Add a device](api-add-device.md)
- [Write values](api-write-values.md)
