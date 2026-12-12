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
(endpoint "minimal-tcp" (transport tcp) (port 1502))

(device "minimal-example"
  (id (modbus 1))
  (point "setpoint" (id (modbus (holding 0))) (static 42) readable writable)          ; never changes
  (point "counter" (id (modbus (holding 1))) (ramp (from 0) (to 100) (step 10) (every-ms 1000) (mode wrap)) readable writable))  ; counts up
```

A config file is a short list of `(name value)` entries. The syntax is inspired by Scheme, but it is
plain data: there is no code to write, only settings to fill in. Start from one of the ready-made
profiles and change what you need.

## Features

- **Ten transports:** Modbus TCP (optionally TLS), UDP, and RTU and ASCII over a serial line, a PTY,
  TCP or UDP.
- **MQTT and real PLCs:** publish a device's points to a broker on change (with retain, credentials and TLS), read and
  write topics with the client, and make elk the master of a real PLC so that actions and machines
  can drive it (with health reporting for every endpoint and remote).
- **19 function codes**, including diagnostics, file records, FIFO queues, device identification and
  your own vendor codes.
- **Realistic data:** 16, 32 and 64-bit integers, floats, strings, any word and byte order; values that
  ramp, follow a setpoint, drift, wear out or are driven by a scripted state machine.
- **Faults on demand:** delays, drops, errors, corrupted frames, disconnects and restarts, by
  chance or by schedule.
- **Observable:** health and readiness endpoints, Prometheus metrics, JSON logs, and a runtime
  control API.
- **Embeddable:** a small C library and a Python package for tests and scripts, with a Modbus client
  (master) in both to read and write any server over every transport. Whatever a config can
  describe (behaviours, faults, machines, point actions), C and Python can build too.
- **Easy to deploy:** one binary, a hardened Docker image and Kubernetes manifests.
- **Platforms:** Linux first; the binary and its C tests also build and run on macOS and FreeBSD (with the library, install and Python package, see
  [Build from source](docs/user/building.md#macos); other BSDs untested, see [FreeBSD and other BSDs](docs/user/building.md#freebsd-and-other-bsds)) and natively on Windows ([experimental](docs/user/windows/windows-native.md)).

See [What elk does](docs/user/features.md) for the full table.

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

The documentation is organised by what you are trying to do.

**Start and learn**

| I want to | Read |
|---|---|
| try elk in five minutes | [Get started](docs/user/get-started.md), [Playground](docs/user/playground.md) |
| learn it step by step | [Tutorial](docs/user/tutorial/tutorial-start.md) |
| see everything it can do | [What elk does](docs/user/features.md) |

**How-to guides**

| I want to | Read |
|---|---|
| start from a ready-made device | [Using a profile](docs/user/profiles/using-profiles.md), [Profile catalog](docs/user/profiles/profile-catalog.md) |
| convert a vendor register map | [Importing a register map](docs/user/import/import-overview.md) |
| run it in a container | [Run elk in Docker](docs/user/deployment/docker.md), [Kubernetes](docs/user/deployment/kubernetes.md) |
| monitor or control it | [Health, readiness and metrics](docs/user/observability/http-endpoint.md), [Runtime control API](docs/user/observability/api/control-api.md), [Logs](docs/user/observability/logs.md) |
| use it from code | [Embedding elk in C](docs/user/library/library-start.md), [Using elk from Python](docs/user/python/python-start.md) |
| use it on Windows | [Running elk on Windows](docs/user/windows/windows-route.md) |
| build with other options | [Build from source](docs/user/building.md) |

**Reference**

| I want to | Read |
|---|---|
| look up a config entry | [Config reference](docs/user/config/format.md) |
| look up a command-line option | [Command line](docs/user/command-line.md) |
| know what the server answers | [Function codes](docs/user/modbus/function-codes.md), [Exception codes](docs/user/modbus/exceptions.md) |
| pick a transport | [Transports](docs/user/transports/transports.md) |

**Explanation and contributing**

| I want to | Read |
|---|---|
| understand how Modbus is supported | [Modbus support](docs/user/modbus/modbus-overview.md) |
| work on elk itself | [CONTRIBUTING.md](CONTRIBUTING.md), [Architecture](docs/dev/architecture.md), [Release process](docs/dev/release.md) |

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
