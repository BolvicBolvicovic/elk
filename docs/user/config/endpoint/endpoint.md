# `(endpoint ...)`

Selects the link and framing and the listen, serial, timing, TLS and HTTP options of one endpoint; repeat it, each with its own name, to run several endpoints from one file.

## Syntax

```scheme
(endpoint "NAME" [(link LINK)] [(modbus FRAMING ...) | (mqtt ...)] [(port N)] [(address "ADDR")] [(seed N)] ...)
```

## Default

If the form is omitted: no endpoint is created; the file simulates its devices and serves its remotes. `elk`
accepts it, logs a warning that there is no endpoint to run, and keeps simulating the devices in
its frame loop until Ctrl-C (exit 0); the devices tick at least every 10 ms even with no client.
`--check` validates the same file without starting anything. `--web` and `--endpoint ID` apply to an
endpoint of the config, so with no endpoint `elk` rejects them with an error and exit status 2.

## Valid in

- top level, once for a single endpoint, up to 8 times, each with its name

## Behaviour

The name is a string right after `endpoint` and is required, also when the file has a single
endpoint. It is 1-31 lowercase letters, digits or `-` and must be unique in the file. The name
prefixes the endpoint's log lines (`[plant] listening on ...`), the `--check` summary and
`--health --endpoint NAME`. Devices pick their endpoints with [endpoints](../device/endpoints.md).

Only the keys listed for the selected [link and framing](link.md) are accepted. `link`, `modbus` and `mqtt` (an MQTT [broker](mqtt.md), which excludes `modbus`) are allowed in every endpoint; a key that
is present but not allowed is rejected at load time, even if its value would be the default (for
example `(stop-bits 1)` in `tcp` mode). With several endpoints the devices choose theirs with
[endpoints](../device/endpoints.md); without an `(endpoint ...)` form nothing serves the devices.

A file may hold up to 8 `(endpoint ...)` forms. Each runs its own link and framing and all of them run
together in one `elk` process, so one config can serve the same devices over TCP, RTU-over-TCP
and UDP at once, or different devices on different ports. Two endpoints cannot listen on the same
address, port and protocol (TCP and UDP ports are separate), or open the same serial device;
`--check` reports the clash.

## Errors

- `endpoint: name 'X' must be 1 to 31 lowercase letters, digits or '-'`: use a shorter name made of those characters.
- `endpoint N: the name is missing; write it as a string right after (endpoint`: every endpoint needs a name.
- `endpoints N and M both use the name 'X'`: give each endpoint its own name.
- `too many (endpoint ...) forms (max 8)`: a file holds at most 8 endpoints.
- `endpoints 'A' and 'B' both listen on TCP port N (...)`: give them different ports or addresses.
- `endpoints 'A' and 'B' both use the serial device PATH`: one serial line, one endpoint.
- `endpoint: parity is not valid for transport tcp`: the entry is not allowed by the selected transport; move it to a link or framing that supports it or remove it.

## Examples

```scheme
(endpoint "tcp" (port 1502) (address "127.0.0.1") (seed 1))
(device "device-1" (id (modbus 1)) (point "status" (id (modbus (holding 0))) (static 1)))
```

Several endpoints in one file:

```scheme
(endpoint "plant"  (port 1502))
(endpoint "legacy" (link udp) (port 1502))
(device "device-1" (id (modbus 1)) (endpoints "plant" "legacy") (point "status" (id (modbus (holding 0))) (static 1)))
```

## See also

- [transport](link.md)
- [port](port.md)
- [address](address.md)
- [fault](fault.md)
- [endpoints](../device/endpoints.md)
- [Profile multi-endpoint.scm](https://github.com/BolvicBolvicovic/elk/blob/main/profiles/multi-endpoint.scm)
