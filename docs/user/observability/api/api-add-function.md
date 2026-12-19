# Add a function

Adds a user-defined function code, answered by the `(on ...)` cases of a config.

## Syntax

```text
POST /api/devices/{unit}/functions
{"name": "TEXT", "code": N, "cases": "TEXT"}
```

## Valid in

- `(control on)`, on a server started from the library, Python or a config

## Behaviour

- `name` is 1 to 63 lowercase letters, digits or `-`, unique on the device. `code` is the Modbus function
  code, 1 to 127, not one elk implements and not used by the device.
- `cases` is the text of the cases of a config's [`(function ...)`](../../config/device/function.md), such as
  `(on (modbus "01") (reply "AA BB"))`. It is read as data and never evaluated. In JSON each quote inside it is written with a backslash in front, as the example below shows.
- **A callback cannot be sent over HTTP**, like a custom fault: a function that runs host code is added
  with the library or Python.
- The whole body is at most 1024 bytes, and `cases` at most 799 of them.
- A device has at most 8 functions, those of its config included.

## Errors

| Status | When |
|---|---|
| 400 | malformed JSON, an unknown field, a missing `name`, `code` or `cases`, a code over 127, or an escape in `cases` that is not a quote, a backslash, a slash, `n`, `t` or `r` |
| 404 | no device has that unit id |
| 422 | the device refuses: a name that is taken, a code that is built in or taken, `cases` that are not valid, a gateway device, or 8 functions already |

## Examples

```bash
curl -s -X POST -d '{"name":"hello","code":65,"cases":"(on (modbus \"01\") (reply \"AA BB\"))"}' \
  http://127.0.0.1:9102/api/devices/1/functions
```

```json
{"ok":true}
```

## See also

- [List functions](api-list-functions.md)
- [Remove a function](api-remove-function.md)
