# `(endpoint (link ...))` and `(modbus ...)`

Selects how the endpoint's bytes travel (`link`) and how its frames look on that link (`modbus`): Modbus TCP, UDP, RTU or ASCII, on a socket, a PTY or a serial device.

## Syntax

```scheme
(link tcp|udp|pty|serial)
(modbus mbap|rtu|ascii [OPTION ...])
```

## Default

`(link tcp)` and `(modbus mbap)`: Modbus TCP. Both forms may be left out.

## Valid in

- `(endpoint ...)`

## Behaviour

The `link` says how the bytes travel and the `modbus` form how they are framed. Not every pair exists; the ten that do are:

| Link | `mbap` (default) | `rtu` | `ascii` |
|---|---|---|---|
| `tcp` (default) | Modbus TCP on a listen socket, optionally wrapped in TLS | RTU frames on a listen socket (not MBAP) | ASCII frames on a listen socket (not MBAP) |
| `udp` | Modbus UDP: one MBAP ADU per datagram | RTU frames, one per datagram | one `:`...CR LF frame per datagram |
| `pty` | no | Modbus RTU on a new Linux PTY (the slave path is printed at startup) | Modbus ASCII on a new Linux PTY |
| `serial` | no | Modbus RTU on an existing byte-stream device, `(path "PATH")` required | Modbus ASCII on an existing device, `(path "PATH")` required |

`(path ...)` is required on a `serial` link and forbidden on the others. An MBAP frame on a serial line, or any other pair that does not exist, is rejected at load time with a message naming both. A file descriptor link exists in the C and Python APIs only, never in a config.

The settings of the framing go inside the `modbus` form: [`frame-gap-ms`](frame-gap-ms.md), [`strict-t15`](strict-t15.md), [`char-timing`](char-timing.md), [`broadcast-execute`](broadcast-execute.md), and on a TCP link [`baud`](baud.md), the speed RTU timing is derived from. Every other key (`port`, `address`, `path`, the serial line settings, `tls`, ...) is a setting of the endpoint or its link. A key the pair does not support is rejected, even when it has its default value. For how RTU and ASCII frames are delimited, see [serial framing](framing.md).

An endpoint is Modbus (`(modbus ...)`, or nothing for Modbus TCP) or an MQTT broker, never both: write [`(mqtt ...)`](mqtt.md) in place of `(modbus ...)` on a `tcp` link and the endpoint serves the MQTT points of its devices to the clients that connect. A broker on any other link is rejected, with a message naming both. The other direction, elk as a client that publishes to somebody else's broker, is a [remote](../remote/mqtt.md) (`(remote ... (mqtt))`).

### Datagram links

On a `udp` link replies go to the source address of the request, and there are no
connections. Each endpoint accepts only `link`, `modbus`, `port`, `address` and `seed` (an RTU one also
[`broadcast-execute`](broadcast-execute.md) inside `(modbus rtu ...)`); `tls`, `idle-timeout-ms` (there are no connections),
serial line options and RTU timing options are rejected at load time.

- `(modbus mbap)`: unit ids 0-255 are allowed as in Modbus TCP. A datagram must hold exactly one MBAP ADU; others
  (bad protocol id, length mismatch, empty, longer than 260 bytes) are ignored.
- `(modbus ascii)`: unit ids follow the RTU/ASCII rule (1-247; 0 is broadcast and never answered). A
  datagram must hold exactly one complete frame; anything else (no CR LF, extra bytes, two frames,
  bad LRC) is ignored and counted as an FC08 `0x000C` communication error on every device, and empty
  or longer than 515 byte datagrams are dropped without counting.
- `(modbus rtu)`: `baud`, `frame-gap-ms`, `strict-t15` and `char-timing` are rejected because datagram boundaries delimit
  frames, so there is no t3.5/t1.5 timing. Unit ids follow the RTU-over-TCP rule (1-247). A datagram must
  hold exactly one valid RTU frame (CRC checked); otherwise it is ignored.

## Examples

```scheme
(endpoint "tcp" (port 1502) (address "127.0.0.1") (seed 1))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
(endpoint "rtu-pty" (link pty) (modbus rtu (frame-gap-ms 20) (strict-t15 on)) (baud 9600)
        (parity even) (stop-bits 2))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
(endpoint "rtu-device" (link serial) (modbus rtu (broadcast-execute on)) (path "/dev/ttyUSB0") (baud 19200))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
(endpoint "rtu-tcp" (modbus rtu (baud 9600) (broadcast-execute on)) (port 1502) (address "0.0.0.0")
        (idle-timeout-ms 5000))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
(endpoint "ascii-pty" (link pty) (modbus ascii) (data-bits 7) (parity even) (stop-bits 1)) ; 7E1 line
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
(endpoint "ascii-tcp" (modbus ascii) (port 1502) (address "127.0.0.1") (idle-timeout-ms 5000))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
; Modbus UDP: one MBAP ADU per datagram; replies go to the sender's address
(endpoint "udp" (link udp) (port 1502) (address "127.0.0.1"))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
; Modbus ASCII over UDP: one :...CR LF frame per datagram
(endpoint "ascii-udp" (link udp) (modbus ascii) (port 1502) (address "127.0.0.1"))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
; Modbus RTU frames, one per UDP datagram
(endpoint "rtu-udp" (link udp) (modbus rtu (broadcast-execute off)) (port 1502) (address "127.0.0.1"))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

```scheme
(endpoint "ascii-device" (link serial) (modbus ascii) (path "/dev/ttyUSB1"))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [endpoint](endpoint.md)
- [serial framing](framing.md)
- [`(modbus ...)` options](frame-gap-ms.md)
- [path](path.md)
- [MQTT remotes](../remote/mqtt.md)
- [Modbus support](../../modbus/modbus-overview.md)
