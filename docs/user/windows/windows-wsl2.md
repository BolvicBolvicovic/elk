# WSL2

In this page you install a Linux distribution in WSL2, build elk there and run it, the way you would on a Linux machine.

## Set up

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

## Python in WSL

The Python package works inside WSL as on any Linux machine, see
[Using elk from Python](../python/python-start.md):

```bash
make python
pip install ./python
```

## Where next

From here elk is a Linux program in a Linux shell. The default `address` only accepts local clients, and a Windows program is not the same machine as WSL2 in every network transport, so the next page matters if you connect from Windows.

- [Reaching elk from Windows](windows-networking.md) says which `address` to use and which to connect to.
- [Serial devices](windows-serial.md) covers a USB serial adapter attached to WSL.
- [Running elk on Windows](windows-route.md) shows the other ways to run it.
- [Build from source](../building.md) lists the build options.
