# Docker Desktop and WSL2

In this page you run elk in Docker Desktop or WSL2, and pick the `(address ...)` elk listens on and the address your Windows program connects to. Both routes run the normal Linux build; [Running elk on Windows](windows-route.md) helps you choose.

## Docker Desktop

In this page you build the image from a PowerShell prompt and publish its port, so that a Windows program can reach elk. What you publish with `-p` decides who can connect.

Build and run the image as described in [Run elk in Docker](../deployment/docker.md), from a
checkout of the repository:

```powershell
docker build --build-arg VERSION=0.0.1 -t elk:0.0.1 .
docker run --rm -p 127.0.0.1:1502:1502 elk:0.0.1
```

The container config binds `0.0.0.0` inside the container, so the published port works.

### Who can connect

| Who connects | Option |
|---|---|
| Windows programs on the same PC | `-p 127.0.0.1:1502:1502`, then connect to `localhost:1502` |
| Other machines on the network | `-p 1502:1502` (no host address means all host interfaces); allow the connection in the Windows firewall |
| UDP (`(link udp)` with any framing) | add the protocol: `-p 127.0.0.1:1502:1502/udp`; to publish both, repeat `-p` for `/tcp` and `/udp` |

For UDP use a config with `(endpoint "udp" (link udp) (port 1502) (address "0.0.0.0"))`, mounted over
`/etc/elk/elk.scm` as shown in [Run elk in Docker](../deployment/docker.md#use-your-own-config).
The address inside the container must be `0.0.0.0`, like in the default container config;
`127.0.0.1` inside the container cannot be reached through a published port.

### Firewall and UDP

Inbound traffic goes through the Docker Desktop backend process (`com.docker.backend.exe`), so a
Windows firewall rule or prompt applies to that program. Docker's documentation describes the `/udp`
syntax but says nothing specific about UDP on Docker Desktop for Windows, so test UDP with your own
client.

A container reaches a program running on Windows through the name `host.docker.internal`. elk is a
server, so you rarely need this.

## WSL2

In this page you install a Linux distribution in WSL2, build elk there and run it, the way you would on a Linux machine.

### Set up

In PowerShell as administrator, install a distribution and open it:

```powershell
wsl --install -d Ubuntu
```

In the Linux shell, install the build dependencies and build:

```bash
sudo apt update
sudo apt install make clang libssl-dev pkg-config python3 git
git clone --recurse-submodules https://github.com/BolvicBolvicovic/elk.git
cd elk
make
./elk profiles/minimal.scm
```

Without OpenSSL, `make WITH_TLS=0` builds everything except `(tls ...)`. Instead of building, you can
unpack a release tarball (`elk-<version>-linux-x86_64.tar.gz` from the GitHub releases) inside
WSL; it needs the OpenSSL runtime library (`libssl3` on Ubuntu 22.04 and later).

Work in the Linux file system (`~/elk`), not under `/mnt/c`: builds are much faster there.

### Python in WSL

The Python package works inside WSL as on any Linux machine, see
[Embedding elk in C and Python](../library/library-start.md):

```bash
make python
pip install ./python
```

## Reaching elk from Windows

In this page you pick the `(address ...)` elk listens on, and the address your Windows program connects to, for WSL2 in NAT mode, WSL2 in mirrored mode and Docker Desktop.

The default `address` is `127.0.0.1`: only programs on the same machine can connect. A Windows program
and elk in WSL2 are not the same machine unless WSL localhost forwarding or mirrored mode makes
them appear so.

### Summary

| Case | WSL2 NAT | WSL2 mirrored | Docker Desktop |
|---|---|---|---|
| Windows program, TCP | `localhost`, `address "127.0.0.1"` | `127.0.0.1`, `address "127.0.0.1"` | `-p 127.0.0.1:1502:1502`, container binds `0.0.0.0` |
| Windows program, UDP | WSL IP + `address "0.0.0.0"` | `127.0.0.1`, `address "127.0.0.1"` (test it) | `-p 127.0.0.1:1502:1502/udp` |
| Other machines, TCP | `portproxy` + firewall + `address "0.0.0.0"` | Hyper-V firewall rule + `address "0.0.0.0"` | `-p 1502:1502` + firewall |
| Other machines, UDP | not possible with `portproxy`; use mirrored | Hyper-V firewall rule + `address "0.0.0.0"` | `-p 1502:1502/udp` + firewall |

A server reachable by other machines has no authentication (except TLS with client certificates in
`tcp` mode). Open it only on networks you trust.

### WSL2 in the default NAT mode

WSL2 runs in a virtual machine with its own IP address behind a NAT.

- **TCP from Windows on the same PC.** Microsoft documents that an app in the Linux distribution can
  be reached from Windows with `localhost`, and the `.wslconfig` setting `localhostForwarding`
  (default `true`) controls it. Use the default `(address "127.0.0.1")`; `localhost:1502` then works for
  `tcp`, `rtu-tcp` and `ascii-tcp`.
- **UDP from Windows on the same PC.** Do not rely on `localhost`. Microsoft's documentation shows
  localhost access for TCP-style apps only and makes no promise for UDP, and community reports say
  UDP is not forwarded in NAT mode. Use mirrored mode (below), or bind elk to `0.0.0.0` and send
  the datagrams to the WSL IP address.
- **Using the WSL IP address.** Connections to that address count as coming from the LAN, so the app
  must accept LAN connections: set `(address "0.0.0.0")`. Get the address from Windows with
  `wsl hostname -I` (capital `I`).
- **The WSL address can change** when the WSL VM restarts. Look it up again and update the
  `portproxy` rule (delete it and add it again).

#### Other machines on the network

WSL2 is not reachable from the LAN by default. For TCP, forward a Windows port to the WSL address
with `netsh` (PowerShell as administrator) and allow the port in the Windows firewall:

```powershell
netsh interface portproxy add v4tov4 listenport=1502 listenaddress=0.0.0.0 connectport=1502 connectaddress=(wsl hostname -I)
netsh interface portproxy delete v4tov4 listenport=1502 listenaddress=0.0.0.0
```

The second command removes the rule again. `portproxy` only handles TCP (its syntax takes
`protocol=tcp`), so it does not help for `udp`, `ascii-udp` or `rtu-udp`: use mirrored mode for
those. elk needs `(address "0.0.0.0")` here.

### WSL2 in mirrored mode

Mirrored mode needs Windows 11 22H2 or later. It copies the Windows network interfaces into Linux.
Create or edit `%UserProfile%\.wslconfig` on Windows:

```ini
[wsl2]
networkingMode=mirrored
```

Then run `wsl --shutdown` and start WSL again. In this mode Microsoft documents that Windows and WSL
can reach each other through `localhost` (`127.0.0.1`; `::1` is not supported), and that you can
connect to WSL from your LAN. `localhostForwarding` is ignored.

- **Same PC:** the default `(address "127.0.0.1")` is enough; connect to `127.0.0.1:1502` from Windows.
  Microsoft's pages do not describe UDP separately for mirrored mode; test it with your client.
- **Other machines:** use `(address "0.0.0.0")` and connect to the Windows PC address. The Hyper-V
  firewall blocks inbound connections to WSL by default, so allow them in PowerShell as
  administrator, for example for UDP port 1502 (use `-Protocol TCP` for TCP):

  ```powershell
  New-NetFirewallHyperVRule -Name "elk-udp" -DisplayName "elk UDP 1502" -Direction Inbound -VMCreatorId '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -Protocol UDP -LocalPorts 1502
  ```

  To allow all inbound connections instead, use
  `Set-NetFirewallHyperVVMSetting -Name '{40E0AC32-46A5-438A-A0B2-2B479E8F2E90}' -DefaultInboundAction Allow`.
  The normal Windows firewall rules apply as well.

For a USB serial adapter attached to WSL, see [Serial devices](windows-serial.md). [Build from source](../building.md) lists the build options.
