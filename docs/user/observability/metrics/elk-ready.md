# `elk_ready`

1 while the server accepts requests, as `/readyz`.

## Syntax

```text
elk_ready
```

## Valid in

- `gauge`
- always present

## Behaviour

- The value is 1 while the server accepts requests and 0 before it starts, while it stops and while a [restart fault](../../config/endpoint/fault-restart.md) holds the endpoint closed, the same state `/readyz` reports.

## Examples

```text
elk_ready 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
