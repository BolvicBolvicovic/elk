# `elk_bytes_total`

Bytes moved on client connections, datagrams or the serial line, by direction.

## Syntax

```text
elk_bytes_total{direction="received"}
```

## Valid in

- `counter`
- label `direction` (`received` or `sent`)
- always present

## Behaviour

- Counts the bytes the transport reads from and writes to the client connections, the UDP socket or the serial line.
- Under TLS it counts the plaintext, not the encrypted bytes on the wire.
- A datagram counts only when it was accepted (received) or the send succeeded (sent).
- The HTTP endpoint is not included.

## Examples

```text
elk_bytes_total{direction="received"} 144
elk_bytes_total{direction="sent"} 132
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
