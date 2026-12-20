# Remove a remote

Removes a remote and closes its connection.

## Syntax

```text
DELETE /api/remotes/{name}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- Requests still waiting for the remote are dropped, and a gateway request in flight is answered with
  exception 0x0A.
- A remote a device still uses (as its gateway, or in a machine, point action or custom fault) stays: remove
  that device first.
- No request body.

## Errors

| Status | When |
|---|---|
| 404 | no remote has that name |
| 422 | a device still uses the remote |

## Examples

```bash
curl -s -X DELETE http://127.0.0.1:9102/api/remotes/plc
```

```json
{"ok":true}
```

## See also

- [Add a remote](api-add-remote.md)
- [List remotes](api-list-remotes.md)
