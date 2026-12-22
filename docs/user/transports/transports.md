# Transports

An endpoint is where clients connect to elk, and `(endpoint "NAME" (link ...) (modbus ...))` selects how the bytes travel: over TCP or UDP, on a serial line, with or without TLS. The protocol on top of the transport is Modbus today, in ten flavours from Modbus TCP to RTU frames on a serial line, and an MQTT broker on TCP; a new protocol will use the same carriers. The page for each transport is linked below.

A config selects exactly one transport for each endpoint: a `(link ...)` and the `(modbus ...)` framing on it (the table gives the pair of each one). Every transport serves the same devices and the same
[function codes](../modbus/function-codes.md); only the framing and the carrier differ.

Note that an endpoint is only half of the picture. When elk connects *out* to something, for example to publish to an MQTT broker, that is a [remote](../config/remote/index.md) and has its own transport, which is not listed here. See [endpoints and remotes](../explanation/endpoints-and-remotes.md) for the difference.

| Transport | Written as | Framing | Endpoint entries allowed with its link and framing |
|---|---|---|---|
| [`tcp`](transport-tcp.md) | `(link tcp) (modbus mbap)` | Modbus TCP (MBAP) over TCP (listens on an IP address or host name), optionally [TLS-wrapped](transport-tls.md) | `port`, `address`, `seed`, `idle-timeout-ms`, `tls` |
| [`rtu-pty`](transport-rtu.md) | `(link pty) (modbus rtu)` | Modbus RTU over a new Linux PTY (slave path printed at startup) | `seed`, `baud`, `frame-gap-ms`, `strict-t15`, `char-timing`, `broadcast-execute`, `parity`, `stop-bits` |
| [`rtu-device`](transport-rtu.md) | `(link serial) (modbus rtu)` | Modbus RTU over an existing byte-stream device | `path`, `rs485`, `rts-active`, `rts-delay-before-us`, `rts-delay-after-us`, plus the `rtu-pty` entries |
| [`rtu-tcp`](transport-rtu-tcp.md) | `(link tcp) (modbus rtu)` | Modbus RTU frames over a TCP listen socket (listens on an IP address or host name) | `port`, `address`, `seed`, `idle-timeout-ms`, `baud`, `frame-gap-ms`, `broadcast-execute` |
| [`ascii-pty`](transport-ascii.md) | `(link pty) (modbus ascii)` | Modbus ASCII over a new Linux PTY (slave path printed at startup) | `seed`, `baud`, `data-bits`, `parity`, `stop-bits` |
| [`ascii-device`](transport-ascii.md) | `(link serial) (modbus ascii)` | Modbus ASCII over an existing byte-stream device | `path`, `rs485`, `rts-active`, `rts-delay-before-us`, `rts-delay-after-us`, plus the `ascii-pty` entries |
| [`ascii-tcp`](transport-ascii-tcp.md) | `(link tcp) (modbus ascii)` | Raw Modbus ASCII frames over a TCP listen socket (listens on an IP address or host name) | `port`, `address`, `seed`, `idle-timeout-ms` |
| [`udp`](transport-udp.md) | `(link udp) (modbus mbap)` | Modbus UDP: one MBAP ADU per datagram (listens on an IP address or host name) | `port`, `address`, `seed` |
| [`ascii-udp`](transport-ascii-udp.md) | `(link udp) (modbus ascii)` | Modbus ASCII: one `:`...CR LF frame per UDP datagram (listens on an IP address or host name) | `port`, `address`, `seed` |
| [`rtu-udp`](transport-rtu-udp.md) | `(link udp) (modbus rtu)` | Modbus RTU frames, one per UDP datagram (listens on an IP address or host name) | `port`, `address`, `seed`, `broadcast-execute` |
| [MQTT broker](../mqtt-serve.md) | `(link tcp) (mqtt ...)` | An MQTT 3.1.1 and 5 broker for the MQTT points of the devices, in place of `(modbus ...)` (see [`mqtt`](../config/endpoint/mqtt.md)) | `port`, `address`, `seed`, `idle-timeout-ms`, `tls` |

`link` and `modbus` are allowed in every transport (the settings of the framing, `frame-gap-ms`, `strict-t15`, `char-timing`, `broadcast-execute` and the `baud` of an RTU TCP endpoint, go inside `(modbus rtu ...)`). Device transports require `(path "PATH")`; other transports reject it.
Any other entry is rejected at load time, even when its value is the default. See the
[config reference](../config/format.md) for ranges and defaults.

## Addresses

Every network transport listens on loopback (`127.0.0.1`) by default, so it accepts only local clients; [address](../config/endpoint/address.md)
explains how to accept remote ones, what a host name does and why IPv6 and IPv4 need two endpoints. These rules apply to all six network transports.

## Checksums and framing at a glance

| Transport | Frame | Checksum |
|---|---|---|
| `tcp`, `udp` | 7-byte MBAP header + PDU | none |
| `rtu-*` | `[addr][PDU][CRC lo hi]` | CRC-16, low byte first |
| `ascii-*` | `:` + uppercase hex `[addr][PDU][LRC]` + `CR LF` | LRC |

MBAP has no checksum field, so `(fault (kind corrupt) (mode checksum))` is rejected in `tcp` and
`udp`; the RTU and ASCII transports carry checksums and accept it.

## Choosing a transport

- A SCADA, PLC or gateway that speaks Modbus TCP: `tcp`.
- A serial client on the same machine: a PTY transport, which creates a pseudo-terminal and prints its path.
- A real serial port: a `*-device` transport with `(path "/dev/ttyUSB0")`.
- A client that tunnels serial frames over the network: `rtu-tcp` or `ascii-tcp`.
- Datagram clients: `udp`, `rtu-udp` or `ascii-udp`.

## See also

- [Modbus support](../modbus/modbus-overview.md)
- [Config reference: endpoint](../config/endpoint/index.md)
