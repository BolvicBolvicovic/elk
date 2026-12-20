<p align="center">

![elk](docs/assets/elk-lockup.svg)

</p>

# elk

A simulator and test toolkit for industrial devices. You describe a device in a small text file;
`elk` pretends to be that device: it serves it over Modbus (TCP, UDP or a serial byte stream) and
publishes it to MQTT. Point your SCADA, PLC, gateway or test script at it, or use elk as the master
of a real PLC and as a client of a broker to test what sits around your devices. It embeds in C and
Python.

```scheme
(endpoint "minimal-tcp" (port 1502))

(device "minimal-example"
  (id (modbus 1))
  (point "setpoint" (id (modbus (holding 0))) (static 42))          ; never changes
  (point "counter" (id (modbus (holding 1))) (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap))))  ; counts up
```

A config file is a short list of `(name value)` entries. The syntax is inspired by Scheme, but it is
plain data: there is no code to write, only settings to fill in. Start from one of the ready-made
profiles and change what you need.

elk serves Modbus over ten transports (TCP with TLS, UDP, and RTU and ASCII over serial, PTY, TCP or UDP), publishes to MQTT and can act as a broker, injects faults, and embeds in C and Python. It runs on Linux, macOS, FreeBSD and (experimental) native Windows. [What elk does](docs/user/features.md) has the full picture.

## Quick start

```bash
git clone --recurse-submodules https://github.com/BolvicBolvicovic/elk.git
cd elk
make -j$(nproc)                        # builds ./elk
./elk profiles/minimal.scm          # start the simulator on port 1502

# in another terminal:
./tools/modbus_probe.py holding 0 2    # -> [42, <a value that moves>]
```

`./elk --check CONFIG.scm` validates a config without starting the server (silent when it is valid; `--check=verbose` prints the summary). The
[Get started](docs/user/get-started.md) page walks through writing your own config in five minutes.

## Where to go next

- Learn: [Get started](docs/user/get-started.md), the [Playground](docs/user/playground.md) and the [Tutorial](docs/user/tutorial/tutorial-start.md).
- Do: [profiles](docs/user/profiles/using-profiles.md), [Docker and Kubernetes](docs/user/deployment/docker.md), [observability](docs/user/observability/http-endpoint.md), the [C](docs/user/library/library-start.md) and [Python](docs/user/python/python-start.md) libraries, [Windows](docs/user/windows/windows-route.md) and [build options](docs/user/building.md).
- Look up: the [config reference](docs/user/config/format.md), the [command line](docs/user/command-line.md), the [function codes](docs/user/modbus/function-codes.md) and the [transports](docs/user/transports/transports.md).
- Work on elk: [CONTRIBUTING.md](CONTRIBUTING.md), [Architecture](docs/dev/architecture.md) and the [release process](docs/dev/release.md).

## Safe by default

TCP and UDP listeners bind to loopback (`127.0.0.1`) by default, so they accept only local clients.
Bind explicitly to `0.0.0.0` (or `::` for IPv6) to accept remote connections; see
[Transports](docs/user/transports/transports.md#addresses). The plaintext TCP default port is
**1502**, since port 502 needs root on Linux.

## Contributing and security

- [CONTRIBUTING.md](CONTRIBUTING.md) - how to propose changes
- [SECURITY.md](SECURITY.md) - how to report security issues

## License

This project is licensed under the [MIT License](https://github.com/BolvicBolvicovic/elk/blob/main/LICENSE). Third-party components are documented in
[NOTICE.md](NOTICE.md).
