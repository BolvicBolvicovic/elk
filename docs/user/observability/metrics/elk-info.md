# `elk_info`

Always 1; the version and the transport of this endpoint.

## Syntax

```text
elk_info{version="0.0.1",transport="tcp"}
```

## Valid in

- `gauge`
- always present

## Behaviour

- The `version` label is the elk version and `transport` the `(endpoint (transport ...))` of this endpoint.

## Examples

```text
elk_info{version="0.0.1",transport="tcp"} 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
