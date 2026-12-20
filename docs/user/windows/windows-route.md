# Running elk on Windows

In this page you choose how to run elk on Windows. elk is a Linux program, so on Windows you run it in a Linux environment that Windows provides: Docker Desktop or WSL2.

Docker Desktop and WSL2 (Windows Subsystem for Linux 2) both run the normal Linux build. An
experimental [native Windows build](windows-native.md) of the network transports and COM ports exists too
(a zip in the GitHub releases).

## Which route to use

| | Docker Desktop | WSL2 |
|---|---|---|
| Network modes (`tcp`, `udp`, `rtu-tcp`, ...) | yes | yes |
| Nothing to build | yes (build the image once from the `Dockerfile`) | no (build from source, or unpack the release tarball) |
| Serial devices (`rtu-device`, `ascii-device`) | no, Docker Desktop cannot pass Windows COM ports to containers | yes, with `usbipd-win` (the native build opens COM ports directly) |
| Python package | no | yes, inside WSL (the [native build](windows-native.md) also runs it, against `elk.dll`) |

Pick Docker Desktop when the simulator only has to answer over the network. For a serial adapter the
simplest route is the native build, which opens the COM port as Windows sees it. Pick WSL2 when you
need a PTY or want to edit and rebuild elk on Linux.

## Next steps

Once you have picked a route, its page takes you from nothing to a running server.

- [Docker Desktop and WSL2](windows-linux.md): build or install, publish ports, and which `address` to use.
- [Native Windows build](windows-native.md): `elk.exe`, `elk.dll`, COM ports.
- [Serial devices](windows-serial.md): USB serial adapters and COM-port-only tools.
- The last section below helps when something goes wrong.

## Troubleshooting

When elk is running but your Windows program cannot reach it, one of the causes below is usually the reason. The page ends with the sources of the networking advice.

- **Port already in use.** elk fails to bind when another program already uses the port. In NAT
  mode the WSL port is separate from Windows ports; in mirrored mode and with Docker Desktop the
  Windows port is the one that counts. Find the owner on Windows with `netstat -ano | findstr :1502`
  and choose another `(port ...)`.
- **Firewall prompts.** The first time a program listens on a non-loopback address Windows may ask to
  allow it. For Docker Desktop allow `com.docker.backend.exe`. Without the permission, other machines
  time out while `localhost` still works.
- **Works inside WSL but not from Windows.** Check `address`: `127.0.0.1` in NAT mode is only reachable
  through localhost forwarding (TCP). For the WSL IP address or for UDP, use `0.0.0.0` or mirrored
  mode.
- **It worked yesterday.** In NAT mode the WSL IP address can change when WSL restarts. Query it again
  with `wsl hostname -I` and update the `portproxy` rule or your client.
- **Check that elk answers.** Inside WSL, `./elk --health CONFIG.scm` sends one real Modbus
  request to the configured server and exits 0 when it answers (see [Health check](../deployment/health-check.md)).
  From Windows, `tools/modbus_probe.py` tests the full path, and with `(http (port 9102))` in the
  config `curl http://localhost:9102/healthz` tests HTTP, see
  [Health, readiness and metrics endpoint](../observability/http-endpoint.md).

### Sources

- [Accessing network applications with WSL](https://learn.microsoft.com/en-us/windows/wsl/networking) (NAT mode, localhost, LAN access, `portproxy`, mirrored mode, Hyper-V firewall)
- [Advanced settings configuration in WSL](https://learn.microsoft.com/en-us/windows/wsl/wsl-config) (`.wslconfig`, `networkingMode`, `localhostForwarding`)
- [Connect USB devices](https://learn.microsoft.com/en-us/windows/wsl/connect-usb) (`usbipd-win`)
- [netsh interface portproxy](https://learn.microsoft.com/en-us/windows-server/networking/technologies/netsh/netsh-interface-portproxy)
- [Docker Desktop networking](https://docs.docker.com/desktop/features/networking/) and [how-tos](https://docs.docker.com/desktop/features/networking/networking-how-tos/) (`host.docker.internal`, published ports)
- [Docker port publishing](https://docs.docker.com/engine/network/port-publishing/) (`-p`, `/udp`, host address)
- [com0com and hub4com](https://sourceforge.net/projects/com0com/)
