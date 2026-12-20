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

Once you have picked a route, its page takes you from nothing to a running server. The last two pages help when something goes wrong.

- [Docker Desktop](windows-docker.md): build the image, publish ports.
- [WSL2](windows-wsl2.md): install and build.
- [Reaching elk from Windows](windows-networking.md): which `address` and which address to use.
- [Native Windows build](windows-native.md): `elk.exe`, `elk.dll`, COM ports.
- [Serial devices](windows-serial.md): USB serial adapters and COM-port-only tools.
- [Troubleshooting](windows-troubleshooting.md).
