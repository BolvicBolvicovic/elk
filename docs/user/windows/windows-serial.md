# Serial devices on Windows

In this page you connect elk to a serial line on Windows. The serial modes (`rtu-device`, `ascii-device`) run either in the native Windows build, which opens a COM
port directly, or in WSL2 with a USB serial adapter attached to it. Tools that only speak COM ports
can reach elk through a serial-to-TCP bridge.

Docker Desktop cannot pass Windows COM ports (or USB devices) into containers, so serial modes need
the native build or WSL2.

## Native build: open the COM port

The simplest route: unpack the [native Windows build](windows-native.md) and give the port name as
the path, for example `(endpoint "rtu-device" (link serial) (modbus rtu) (path "COM3"))`. The adapter stays a normal Windows
COM port. Port names, line settings and limits are in
[Serial ports](windows-native.md#serial-ports).

## Attach a USB adapter to WSL2

WSL2 has no access to Windows COM ports, but it can use a USB serial adapter that you attach to it
with [usbipd-win](https://github.com/dorssel/usbipd-win). WSL needs a recent kernel (run
`wsl --update` if needed).

In PowerShell as administrator:

```powershell
winget install --interactive --exact dorssel.usbipd-win
usbipd list
usbipd bind --busid 4-4
usbipd attach --wsl --busid 4-4
```

Replace `4-4` with the bus ID of your adapter from `usbipd list`. Keep a WSL window open while you
attach. As long as the adapter is attached to WSL, Windows cannot use it; `usbipd detach --busid 4-4`
gives it back. The attach has to be repeated after the adapter is unplugged or WSL restarts.

In WSL the device appears as `/dev/ttyUSB0` (FTDI, CH340, CP210x) or `/dev/ttyACM0` (CDC). Your user
needs access to it:

```bash
ls -l /dev/ttyUSB0
sudo usermod -aG dialout $USER     # then open a new WSL shell
```

If the device does not appear, `lsusb` shows whether the adapter arrived; the WSL kernel may lack the
driver for it. Then point elk at it:

```scheme
(endpoint "rtu-device"
  (link serial) (modbus rtu)
  (path "/dev/ttyUSB0")
  (baud 19200)
  (parity even))

(device "serial-example"
  (id (modbus 1))
  (point "answer" (id (modbus (holding 0))) (static 42) (note "Always 42")))
```

Use `(link serial) (modbus ascii)` for Modbus ASCII. The serial options are described in
[Modbus RTU](../transports/transport-rtu.md) and the [config reference](../config/format.md).

## Windows software that only talks to a COM port

Some Windows tools can only open a COM port. With the native build, a virtual null-modem pair (for
example com0com) connects them: elk opens one end in `rtu-device` or `ascii-device` mode and the
tool the other. When elk runs in WSL, bridge that COM port to a network connection instead:

1. Run elk in `rtu-tcp` (or `ascii-tcp`) mode with `(address "0.0.0.0")`, reachable from Windows as
   described in [Reaching elk from Windows](windows-linux.md#reaching-elk-from-windows).
2. On Windows, create a virtual COM port with a third-party driver and connect it to the elk TCP
   port with a serial-to-TCP bridge. The open-source com0com (virtual COM port pairs) and hub4com
   (routes data between COM and TCP ports) are meant for this kind of setup, and commercial virtual
   serial port tools do the same. elk does not ship or test them; their setup is described in their
   own documentation.
3. Point the Windows tool at the virtual COM port.

The bridge carries the raw RTU or ASCII frames, which is what `rtu-tcp` and `ascii-tcp` speak, so
elk needs no serial hardware. The baud rate set in the tool has no effect on the TCP link, and
timing-sensitive RTU clients may see frames split differently than on a real wire.

## Where next

A serial bridge is a TCP connection to elk, so the TCP transports below are the ones it speaks. The native build and WSL2 pages say how each route is set up.

- [Modbus RTU over TCP](../transports/transport-rtu-tcp.md)
- [Modbus ASCII over TCP](../transports/transport-ascii-tcp.md)
- [Native Windows build](windows-native.md)
- [WSL2](windows-linux.md#wsl2)
