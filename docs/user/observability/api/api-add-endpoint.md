# Add an endpoint

Opens a new network endpoint on the running context, for the devices assigned to its name.

## Syntax

```text
POST /api/endpoints
{"name": "TEXT", "link": "tcp", "framing": "mbap", "address": "IP", "port": N}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- `name` is required (1 to 31 characters). `link` is `tcp` (default) or `udp`; `framing` is `mbap`
  (default), `rtu`, `ascii` or `mqtt`; `address` is an IP address (default `127.0.0.1`, `0.0.0.0` opts in to remote
  access); `port` is 0 to 65535 (0 is 1502, or 1883 for `mqtt`).
- `mqtt` makes the endpoint an [MQTT broker](../../config/endpoint/mqtt.md) on a `tcp` link, anonymous (a login is
  set from the library or a config), for the devices assigned to the name; each needs an MQTT prefix.
- The endpoint serves the devices assigned to its name, as they are at this moment: assign them first with
  [Add a device](api-add-device.md) (`PUT .../endpoints/{name}`). Without one the request is refused.
- Serial lines, PTYs, file descriptors, TLS, HTTP and fault options are out of scope here: use the library or
  a config.
- Up to 8 endpoints per context. The new endpoint serves from the next step of the context.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown field or one that belongs to another route, a link or framing that is not offered |
| 409 | an endpoint already has that name |
| 422 | the context refuses: no device is assigned to the name, the pair of link and framing does not exist, the port is taken, or 8 endpoints exist |

## Examples

```bash
curl -s -X POST -d '{"name":"east","port":1503}' http://127.0.0.1:9102/api/endpoints
```

```json
{"ok":true}
```

## See also

- [Remove an endpoint](api-remove-endpoint.md)
- [List endpoints](api-list-endpoints.md)
