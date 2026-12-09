# `(remote ...)`

Declares a real PLC that point actions and machines can write to and read from.

## Syntax

```scheme
(remote "NAME"
  (mode tcp)               ; tcp, udp, rtu-tcp, rtu-udp, ascii-tcp, ascii-udp, rtu-device or ascii-device
  (address "127.0.0.1")       ; network modes: an IP address
  (port 502)
  (unit-id 1)
  (timeout-ms 1000)
  (retries 0)
  (byte-timeout-ms 0)
  (path "/dev/ttyUSB0")    ; rtu and ascii: the serial device
  (baud 19200) (data-bits 8) (parity none) (stop-bits 1)
  (tls (ca-certificate "ca.pem") (certificate "client.pem") (private-key "client.key")
       (server-name "plc") (verify #t)))
```

## Default

`mode tcp`, `address "127.0.0.1"`, `unit-id 1`, `timeout-ms 1000`, `retries 0`, `byte-timeout-ms 0`; for
the serial modes 8 data bits, no parity and 1 stop bit.

## Valid in

- the top level of the file, in any position: remotes are read before the devices, so an action may name
  a remote declared below it

## Behaviour

The options are those of a [client](../../library/library-client.md) (`elk_client_options_t`, and
the arguments of the Python `Client`), and their meaning is the same:

| Option | Meaning |
|---|---|
| `mode` | Framing and carrier: `tcp` (MBAP), `udp`, `rtu-tcp`, `rtu-udp`, `ascii-tcp`, `ascii-udp`, or a serial line with `rtu-device` or `ascii-device` (the names of the endpoint modes) |
| `address`, `port` | Network modes. `address` must be an IP address, because a name would be resolved while the servers wait. `port` is required (802 with `tls`) |
| `path`, `baud`, `data-bits`, `parity`, `stop-bits` | Serial modes. `path` is required; RTU uses 8 data bits; `parity` is `none`, `even`, `odd`, `mark` or `space` |
| `rs485`, `rts-active`, `rts-delay-before-us`, `rts-delay-after-us` | Serial modes: RS-485 direction control with the driver, as for an [endpoint](../endpoint/rs485.md): `rs485` is `off` (default), `kernel` (the driver toggles RTS) or `rts` (elk toggles RTS itself, with exact delays; the reply timeout then starts when RTS is released), `rts-active` is `high` (default) or `low`, the delays are 0 to 100000 microseconds |
| `unit-id` | The unit the calls ask when they do not name one: 1 to 255 in `tcp` and `udp`, 1 to 247 elsewhere |
| `timeout-ms` | How long to wait for each reply, 1 to 86400000 |
| `retries` | Extra attempts after a timeout, 0 to 10; other errors are not retried |
| `byte-timeout-ms` | Stream modes: longest gap between the bytes of one reply, 0 = off |
| `tls` | TLS over TCP (`tcp` mode, a build with TLS): `ca-certificate` is the CA that signed the PLC (the system store when absent), `certificate` and `private-key` a client certificate, `server-name` the name to check, `verify #f` trusts anyone |

The name is 1 to 31 letters, digits, `.`, `-` or `_` and is unique in the context, counting remotes that were
declared with the library before the file was loaded. At most 8 remotes per context.

Nothing is connected when the file is loaded: the remote connects on its first request and reconnects
after a failure. On the native Windows build a serial line's path is a COM port (`COM3`).

## Errors

- `too many (remote ...) forms (max 8)`: a context has at most 8 remotes.
- `expected (remote "NAME" OPTION ...)`: the name is a string right after `remote`.
- `remote: name 'NAME' must be 1 to 31 letters, digits, '.', '-' or '_'`: choose another name.
- `remote 'NAME' is declared more than once`: names are unique, also against remotes declared in code.
- `remote 'NAME': a port is required (port N)`: network remotes need a port, except with `tls`.
- `remote 'NAME': address 'ADDRESS' must be an IP address (a name would be resolved while the servers wait)`: write the address.
- `remote: host was renamed; use (address "...")`: the old key `host` is no longer accepted.
- `remote 'NAME': OPTION is not valid in MODE mode`: for example `path` in `tcp` mode or `port` in `rtu-device` mode.
- `remote 'NAME': MODE mode needs (path "DEVICE")`: serial modes need the device.
- `remote 'NAME': rtu-device mode uses 8 data bits`: RTU frames are 8-bit.
- `remote 'NAME': tls is only valid in tcp mode`: TLS wraps MBAP only.
- `tls: built without TLS support`: the binary was built with `WITH_TLS=0`.

## Examples

```scheme
(remote "plc" (address "10.0.0.20") (port 502) (unit-id 3) (timeout-ms 300) (retries 1))

(remote "drive" (mode rtu-device) (path "/dev/ttyUSB0") (baud 19200) (parity even) (unit-id 7))

(device "device-1" (unit-id 1)
  (holding 0 (static 0)
    (on-write (remote-write "plc" (holding 0) self))))
```

## See also

- [`remote-write`](remote-write.md) and [`remote-read`](remote-read.md)
- [Remotes](index.md)
