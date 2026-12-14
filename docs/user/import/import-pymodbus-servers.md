# Servers and what is not supported

How a pymodbus `server_list` entry becomes a `(endpoint ...)` section, and what the importer leaves out.

## Servers

| `comm` / `framer` | elk transport |
|---|---|
| `tcp` / `socket` | `tcp` (`host` becomes `address`, `port` the port) |
| `tcp` / `rtu` | `rtu-tcp` |
| `tcp` / `ascii` | `ascii-tcp` |
| `udp` / `socket`, `rtu`, `ascii` | `udp`, `rtu-udp`, `ascii-udp` |
| `serial` / `rtu`, `ascii` | `rtu-device`, `ascii-device` (`port` is the path, `baudrate`, `parity` N/E/O, `stopbits`, and for ASCII `bytesize` 7 or 8) |
| `tls` / `tls` | `tcp` with `(tls (certificate ...) (private-key ...) (require-client-certificate off))` and a warning: add a `ca-certificate` to require client certificates |

Anything else gets a warning and no endpoint section.

## Not supported

- The code of custom Python actions: it is Python and cannot be imported, so each custom action
  becomes a stub to fill in (see [custom actions](import-pymodbus.md)). The other actions on `bits`
  and strings keep the initial value as a static value and a warning is written. (`timestamp` on
  registers is mapped to clock points and `reset` to a failing read, see
  [the reset action](import-pymodbus.md).)
- `invalid`: ignored. Every address without a point already answers exception 02 in elk.
- `type exception` (rejecting requests that split a 32-bit value) and the pymodbus HTTP interface.
- A pymodbus server with a `device_id` answers that unit id only, and the importer follows it; without
  one it answers every unit id and the importer writes `(any-unit on)` (`--exact-unit` omits it).
  With `--all-devices` only the assigned unit ids answer.
- Bit addresses above coil 65535.

## Where next

The servers are the part of a pymodbus file that is not a register map. For the registers themselves, and for how to run the result, read on.

- [Importing a pymodbus simulator file](import-pymodbus.md)
- [Transports](../transports/transports.md)
