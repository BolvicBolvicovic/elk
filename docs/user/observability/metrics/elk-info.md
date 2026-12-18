# `elk_info`

Always 1; the version, link and framing of this endpoint.

## Syntax

```text
elk_info{version="0.0.1",link="tcp",framing="mbap"}
```

## Valid in

- `gauge`
- always present

## Behaviour

- The `version` label is the elk version and `link` and `framing` the `(endpoint (link ...) (modbus ...))` of this endpoint (`tcp` and `mbap` by default).

## Examples

```text
elk_info{version="0.0.1",link="tcp",framing="mbap"} 1
```

## See also

- [Metrics endpoint](../http-endpoint.md)
- [Metrics](metrics.md)
