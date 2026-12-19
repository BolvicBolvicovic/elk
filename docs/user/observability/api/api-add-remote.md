# Add a remote

Declares a PLC the context is the master of.

## Syntax

```text
POST /api/remotes
{"name": "TEXT", "link": "tcp", "framing": "mbap", "address": "IP", "port": N, "unit": N}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- `name` and `unit` (the Modbus unit id of the PLC's device, 0 to 255) are required. `link`, `framing`,
  `address` and `port` are as for [Add an endpoint](api-add-endpoint.md), and `address` is an IP literal,
  not a name.
- The remote connects when something first uses it, and reconnects after a failure. It is listed by
  [List remotes](api-list-remotes.md).
- Serial lines, TLS and MQTT remotes are out of scope here.
- Up to 8 remotes per context.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown field, a missing `name` or `unit`, a link or framing that is not offered |
| 409 | a remote already has that name |
| 422 | the context refuses: the address is not an IP address, or 8 remotes exist |

## Examples

```bash
curl -s -X POST -d '{"name":"plc","address":"192.168.1.20","port":502,"unit":1}' http://127.0.0.1:9102/api/remotes
```

```json
{"ok":true}
```

## See also

- [Remove a remote](api-remove-remote.md)
- [List remotes](api-list-remotes.md)
