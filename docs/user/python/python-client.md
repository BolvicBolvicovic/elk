# Reading and writing a Modbus server from Python

In this chapter we use \ref elk::core::Client "Client" to read and write a Modbus server from a script or a test, without a third-party Modbus library.

A Client is a Modbus master. It is independent of every \ref elk::core::Context "Context" and \ref elk::core::Endpoint "Endpoint": it writes to an endpoint over the wire. So it can query a server that runs in the same process on its background thread, the `elk` binary, or a real device. It wraps the [C client](../library/library-client.md).

## Connect and call

```python
import elk

with elk.Client(link="tcp", address="127.0.0.1", port=1502, unit=1, timeout_ms=1000) as c:
    print(c.read("holding", 0, "u16", count=4))        # [100, 101, 102, 103]
    c.write("holding", 10, "u16", 500)
    c.write("holding", 20, "u16", [0x41C8, 0x0000])
    c.mask_write_register(30, 0x00FF, 0x0F00)
    print(c.read("coil", 0, "bool", count=8))                    # [False, True, ...]
    print(c.request(0x41, b"\x01"))              # any function code: the reply data as bytes
```

The constructor takes these settings:

- `link` is `"tcp"` (the default), `"udp"` or `"serial"`, and `framing` is `"mbap"` (the default), `"rtu"` or `"ascii"`: `link="tcp", framing="rtu"` is RTU over TCP. A client has no PTY or fd link.
- A serial line also takes `path`, `baud`, `data_bits`, `parity` and `stop_bits`, and for an RS-485 bus `rs485=Rs485Options(...)` with `mode`, `rts_active_low`, `rts_delay_before_us`, `rts_delay_after_us` and `set_rts`. See [RS-485](../transports/transport-rtu.md#rs-485).
- `address` is an IP address or a host name. A name is resolved when the client connects (see [the C client](../library/library-client.md)).
- `unit` is the default unit id. Every call takes `unit=` to ask another one.
- `retries` repeats a call that timed out.

The client connects on the first call (or on \ref elk::core::Client::connect "connect()"), and again on the first call after a connection error.

Bits and registers move with `read()` and `write()`, which pick the function code from the table and the count (the first section below, [Reading and writing one point](#reading-and-writing-one-point), has them in full). The other function codes have a method each. Here is every call, with the function code it sends:

| Call | Function code | Returns |
|---|---|---|
| `read("coil", address, "bool", count=n)` | 01 | list of bool |
| `read("discrete", address, "bool", count=n)` | 02 | list of bool |
| `read("holding", address, "u16", count=n)` | 03 | list of int |
| `read("input", address, "u16", count=n)` | 04 | list of int |
| `write("coil", address, "bool", value)` | 05 | |
| `write("holding", address, "u16", value)` | 06 | |
| `write("coil", address, "bool", [values])` | 15 | |
| `write("holding", address, "u16", [values])` | 16 | |
| `mask_write_register(address, and_mask, or_mask)` | 22 | |
| `read_write_registers(read_address, read_count, write_address, values)` | 23 | list of int |
| `read_exception_status()` | 07 | int |
| `diagnostics(sub_function, data=b"")` | 08 | the reply data as bytes |
| `get_comm_event_counter()` | 0B | `CommEventCounter(status, event_count)` |
| `get_comm_event_log()` | 0C | `CommEventLog(status, event_count, message_count, events)` |
| `report_server_id()` | 11 | the report as bytes |
| `read_file_records([(file, record, length), ...])` | 14 | list of lists of int |
| `write_file_records([(file, record, values), ...])` | 21 (0x15) | |
| `read_fifo(address)` | 24 (0x18) | list of int |
| `canopen_request(request)` | 43 (MEI 13) | the reply bytes after `2B 0D` |
| `read_device_identification(read_code=1, object_id=0)` | 43 (MEI 14) | `DeviceIdentification(conformity, objects)` |
| `request(function_code, data=b"")` | any | the reply data as bytes |

`read_device_identification()` follows up a server that says more objects follow, so a device with many objects is read completely.

`canopen_request()` takes and returns the raw bytes after `2B 0D`. A failure of the CANopen service raises \ref elk::core::ModbusException "ModbusException" with `code == 255` and the failure bytes in `.data`.

```python
print(c.read_file_records([(1, 0, 2), (1, 4, 1)]))     # [[10, 11], [14]]
print(c.read_fifo(100))                                  # [4660, 22136, 42]
print(c.read_device_identification(3).objects)           # every object, however many replies it took
```

Registers are raw 16-bit values. Four helpers turn them into numbers and text and back:

- \ref elk::core::registers_to_value "registers_to_value()" and \ref elk::core::value_to_registers "value_to_registers()" decode and encode numbers with the encoding of the simulator's points, for every type and every word and byte order. `ABCD` is `high-first` with `big`, `CDAB` is `low-first` with `big`, and `BADC` and `DCBA` use `little`. 64-bit integers are exact.
- \ref elk::core::registers_to_text "registers_to_text()" and \ref elk::core::text_to_registers "text_to_registers()" do the same for ASCII text.

```python
regs = c.read("holding", 0, "u16", count=2)
temperature = elk.registers_to_value(regs, "f32", word_order="low-first")   # 25.0
c.write("holding", 20, "u16", elk.value_to_registers(25.0, "f32", word_order="low-first"))
print(elk.registers_to_text(c.read("holding", 40, "u16", count=8)))
```

## Byte timeout and TLS

`byte_timeout_ms=50` fails a call with `Status.TIMEOUT` when, once the first byte of a reply has arrived, no further byte comes within 50 ms. It applies to stream and serial modes, and `timeout_ms` still bounds the whole wait.

TLS is `Client(tls=True, tls_ca_certificate=..., tls_certificate=..., tls_private_key=..., tls_server_name=..., tls_verify=True)` in `"tcp"` mode, with port 802 by default. The server is verified against `tls_ca_certificate` (the system trust store when omitted) and `tls_server_name` (`address` when omitted). A library built without TLS raises `ElkError` with `Status.UNSUPPORTED`. See [the C client](../library/library-client.md) for the details.

```python
with elk.Client(address="plc.example", tls=True, tls_ca_certificate="ca.pem",
                   tls_certificate="client.pem", tls_private_key="client.key") as c:
    print(c.read("holding", 0, "u16", count=4))
```

## Errors

A Modbus exception raises \ref elk::core::ModbusException "ModbusException", a subclass of \ref elk::core::ElkError "ElkError", with the exception code in `.code`.

Everything else is an `ElkError` whose `status` says what happened:

- `Status.TIMEOUT`: no reply, after the retries.
- `Status.IO`: connect, send or receive failed, or the server closed the connection.
- `Status.FRAME`: a malformed reply.
- `Status.INVALID`: a bad argument, nothing sent.

```python
try:
    c.read("holding", 5000, "u16", count=1)
except elk.ModbusException as e:
    print("exception", e.code)                   # 2: illegal data address
except elk.ElkError as e:
    print(e.status, e)                           # Status.TIMEOUT, ...
```

## Reading and writing one point

`read()` and `write()` move a *value* of a point instead of raw registers (`elk_client_read()` and `elk_client_write()` in C). They take the table, the address and the type, and `length`, `word_order` and `byte_order` where the type needs them. They pick the function code and decode or encode for us.

A read returns a `bool`, an `int` (exact for the 64-bit types), a `float` or a `str`, by the type. A write takes the same.

A write must fit the type exactly. An integer type refuses a fraction or a number outside its range (`ElkError` with `Status.INVALID`, nothing is sent). A float type rounds. Only coils and holding registers can be written. A read never waits for a change; it returns what the server holds now.

```python
c.write("holding", 10, "u64", 2**64 - 1)               # one write, four registers
print(c.read("holding", 10, "u64"))                      # 18446744073709551615, exact
print(c.read("holding", 40, "string", length=8))         # "ELK-1"
c.write("coil", 0, "bool", True)
```

### Blocks and raw registers

To move several values in one request we give `count` to `read()`, or a list to `write()`. The result of a read is a list. The type says what each value is: `"u16"` is a raw register, `"bool"` a bit, `"f32"` two registers.

```python
print(c.read("holding", 0, "u16", count=4))              # [100, 101, 102, 103], the raw registers
print(c.read("coil", 0, "bool", count=8))                # eight bits
c.write("holding", 20, "f32", [1.5, 2.5])                # one write of four registers
c.write("holding", 30, "u16", [0x41C8, 0x0000])          # raw registers, as they are
```

A request takes at most 125 registers or 2000 bits to read, and 123 registers or 1968 bits to write. A string is always one value.

The methods above stay for the function codes that are not a read or a write of values.

## Talking to an MQTT broker

The same client talks to an MQTT broker when we pass `framing="mqtt"`. That has [a page of its own](../library/library-mqtt-client.md).

## Against a server of the same process

```python
import elk

with elk.Context() as ctx:
    dev = ctx.add_device(1)
    dev.add_point("holding", 0, "u16", 1234)
    dev.add_endpoint("main")
    with ctx.serve(name="main", port=0).start() as endpoint:   # steps on a background thread
        with elk.Client(port=endpoint.port) as c:
            assert c.read("holding", 0, "u16", count=1) == [1234]
```

The endpoint serves the devices that list its id (`add_endpoint`), and `port=0` picks a free port.

The server must be started (`start()`). The client blocks until the reply arrives, so it cannot share the thread that steps the server.

A Client takes its own lock per call, so threads may share one, though it handles one request at a time. We use one Client per thread to talk in parallel.

## From asyncio

\ref elk::core::AsyncClient "AsyncClient" has the same constructor and methods as coroutines (`await c.read("holding", 0, "u16", count=4)`), and never blocks the event loop. See [asyncio](python-asyncio.md).

## Where next

- [Talking to an MQTT broker from Python](../library/library-mqtt-client.md) for the same client against a broker.
- [Reading and writing a Modbus server from C](../library/library-client.md) for the C API under it.
- [Using elk in an asyncio program](python-asyncio.md) to serve in the event loop and use `AsyncClient`.
- [Testing with pytest or unittest](python-testing.md) to use a Client and a server in one test.
- [User-defined function codes](../modbus/user-defined-function-codes.md#calling-a-user-defined-code-with-the-elk-client) for `request()` with a vendor code.
