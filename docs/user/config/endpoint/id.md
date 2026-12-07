# `(endpoint (id ...))`

Names an endpoint so devices can say which endpoints serve them.

## Syntax

```scheme
(id "NAME")
```

## Default

none. With a single `(endpoint ...)` the id is optional and the endpoint is the default one; with
several, every endpoint needs its own.

## Valid in

- all modes

## Behaviour

A file may hold up to 8 `(endpoint ...)` forms. Each runs its own transport and all of them run
together in one `elk` process, so one config can serve the same devices over TCP, RTU-over-TCP
and UDP at once, or different devices on different ports. `NAME` is 1-31 letters, digits, `.`, `-`
or `_` and must be unique in the file. The id prefixes the endpoint's log lines (`[plant] listening
on ...`), the `--check` summary and `--health --endpoint NAME`. Devices pick their endpoints with
[endpoints](../device/endpoints.md). Two endpoints cannot listen on the same address, port and
protocol (TCP and UDP ports are separate), or open the same serial device; `--check` reports the
clash.

## Errors

- `endpoint: id 'X' must be 1 to 31 letters, digits, '.', '-' or '_'`: use a shorter name made of those characters.
- `endpoint N has no (id "NAME"); every endpoint needs one when the file has several`: add `(id ...)` to every endpoint.
- `endpoints N and M both use id 'X'`: give each endpoint its own id.
- `too many (endpoint ...) forms (max 8)`: keep at most 8 endpoints.
- `endpoints 'A' and 'B' both listen on TCP port N (...)`: give them different ports or bind addresses.
- `endpoints 'A' and 'B' both use the serial device PATH`: one serial line, one endpoint.

## Examples

```scheme
(endpoint (id "plant")  (mode tcp)     (port 1502))
(endpoint (id "legacy") (mode udp)     (port 1502))
(device (unit-id 1) (endpoints "plant" "legacy") (holding 0 (static 1)))
```

## See also

- [endpoints](../device/endpoints.md)
- [endpoint](endpoint.md)
- [Profile multi-endpoint.scm](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/multi-endpoint.scm)
