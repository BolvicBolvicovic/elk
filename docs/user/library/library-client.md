# Reading and writing a Modbus server from C and Python

In this chapter we use the elk client to read and write a Modbus server. We open a client, read and write values with two calls, and then reach the function codes that have a call of their own. The server can be a real device, the `elk` binary or a server of our own process.

In Python the same client is \ref elk::core::Client "Client", a Modbus master that needs no third-party Modbus library; \ref elk::core::AsyncClient "AsyncClient" has the same constructor and methods as coroutines and never blocks the event loop (see [asyncio](../python/python-asyncio.md)).

The server side of the library simulates devices. The client side does the opposite: it is a Modbus master that sends requests to an endpoint and returns the replies.

An @ref elk_client_t "elk_client_t" is independent of every @ref elk_t "elk_t" and of every server. It writes to an endpoint over the wire (or a serial line) and shares no memory with the server, even when the server is in the same process on another thread.

## Open a client

We start from a zeroed @ref elk_client_options_t "elk_client_options_t" (TCP to `127.0.0.1:1502`, 1000 ms timeout, no retries), change what we need and open the client:

```c
elk_client_options_t o = { 0 };
o.link.kind = ELK_LINK_TCP;                /* or ELK_LINK_UDP, ELK_LINK_SERIAL */
o.framing   = ELK_FRAMING_MODBUS_RTU;      /* or MBAP (the default), ASCII */
o.link.tcp.address    = "192.168.1.20";        /* an IP address or a host name */
o.link.tcp.port       = 502;
o.timeout_ms = 500;
o.retries    = 2;                     /* extra attempts after a timeout */
o.byte_timeout_ms = 50;               /* stream modes: longest gap inside one reply (0 = off) */

elk_client_t* c = NULL;
if (elk_client_open(&o, &c) != ELK_OK)
	fprintf(stderr, "client: %s\n", elk_last_error(NULL));
```

```python
with elk.Client(link="tcp", framing="rtu", address="192.168.1.20", port=502,
                timeout_ms=500, retries=2, byte_timeout_ms=50, unit=1) as c:
    ...
```

In Python the options are keywords of the constructor: `link` is `"tcp"` (the default), `"udp"` or `"serial"`, `framing` is `"mbap"` (the default), `"rtu"` or `"ascii"` (`link="tcp", framing="rtu"` is RTU over TCP), a serial line also takes `path`, `baud`, `data_bits`, `parity`, `stop_bits` and `rs485=Rs485Options(...)`, and `unit` is the default unit id (every call takes `unit=` to ask another one). The client connects on the first call (or on \ref elk::core::Client::connect "connect()") and again on the first call after a connection error.

| Link | Settings (the `link` member of that name) |
|---|---|
| `ELK_LINK_TCP` | `tcp`: `address`, `port`, `tls` |
| `ELK_LINK_UDP` | `udp`: `address`, `port` |
| `ELK_LINK_SERIAL` | `serial`: `path`, `baud`, `data_bits`, `parity`, `stop_bits`, and for an RS-485 bus the `rs485` member (a @ref elk_rs485_options_t "elk_rs485_options_t": `mode`, `rts_active_low`, `rts_delay_before_us`, `rts_delay_after_us`, `set_rts`, `set_rts_user`) |

A client takes MBAP on a TCP or UDP link, RTU or ASCII on any of the three, and MQTT on a TCP link. A PTY or an fd link is for servers, and the client refuses it, as it refuses any pair that does not exist (`ELK_ERR_INVALID`, with a message naming the framing and the link).

@ref elk_client_open "elk_client_open()" only checks the options and allocates. The first call makes the connection. We call @ref elk_client_connect "elk_client_connect()" to connect at once and learn early that the endpoint is not there.

A failed open has no client yet to own its message, so the library keeps it per thread, like the message of @ref elk_modbus_probe "elk_modbus_probe()". We read it with `elk_last_error(NULL)`. Every later call reports its error through its return value, and the client keeps the text: @ref elk_client_last_error "elk_client_last_error()".

## Read and write

Every call names the unit id of the server to ask (the unit of `elk_modbus_request_t` is its first member; the target of elk_client_read() and elk_client_write() holds it in `device`), and returns an @ref elk_result_t "elk_result_t". Bits and registers move with two calls, @ref elk_client_read "elk_client_read()" and @ref elk_client_write "elk_client_write()". The other function codes are kinds of one call, listed [below](#one-request-per-function-code).

```c
elk_target_t holding = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .count = 4 };
elk_value_t  regs[4];

if (elk_client_read(c, &holding, regs) != ELK_OK)		/* four raw registers: function code 03 */
	fprintf(stderr, "read: %s\n", elk_client_last_error(c));

holding.ids[0].protocol = ELK_PROTOCOL_MODBUS;

holding.ids[0].address = 10;
holding.count = 0;						/* zero is one value */
elk_client_write(c, &holding, &ELK_U16(500));			/* function code 06 */
elk_modbus_request(c, &(elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_MASK_WRITE_REGISTER,
                    .payload.mask_write_register = { 30, 0x00FF, 0x0F00 } });	/* function code 22 */
```

```python
print(c.read("holding", 0, "u16", count=4))        # [100, 101, 102, 103]: function code 03
c.write("holding", 10, "u16", 500)                 # function code 06
c.mask_write_register(30, 0x00FF, 0x0F00)          # function code 22
print(c.read("coil", 0, "bool", count=8))          # [False, True, ...]
```

### Reading and writing one point

@ref elk_client_read "elk_client_read()" and @ref elk_client_write "elk_client_write()" move the *value* of a point, one exchange each. A raw register is a value of type `ELK_TYPE_U16`.

The target is an @ref elk_target_t "elk_target_t". It holds the ids (`ids`, the same @ref elk_id_t array as a point: the `ELK_PROTOCOL_MODBUS` entry is the table and the first address) the server's device (`device`, `ELK_MODBUS_UNIT(n)`: the unit id to ask, which MQTT ignores) and the register layout (`type`, `word_order`, `byte_order`, `length`, as at @ref elk_point_t) and `count`. It has nothing of what makes a point simulate, so a program that only talks to a server never fills in a point.

The call picks the function code (01, 02, 03 or 04 to read; 05, 06 or 16 to write). It decodes or encodes the registers with @ref elk_modbus_registers_to_value "elk_modbus_registers_to_value()" and @ref elk_modbus_value_to_registers "elk_modbus_value_to_registers()". The value is an @ref elk_value_t, the type the device calls use, so a 64-bit integer is exact.

```c
elk_target_t level = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 10), .type = ELK_TYPE_U64 };
elk_target_t name  = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 40), .type = ELK_TYPE_STRING, .length = 8 };
elk_value_t big = ELK_U64(UINT64_MAX);
char        text[17];
elk_value_t site = { .text = text, .text_capacity = sizeof text };

elk_client_write(c, &level, &big);		/* one write, four registers */
elk_client_read(c, &name, &site);		/* site.text is "ELK-1" */
```

```python
c.write("holding", 10, "u64", 2**64 - 1)               # one write, four registers
print(c.read("holding", 10, "u64"))                      # 18446744073709551615, exact
print(c.read("holding", 40, "string", length=8))         # "ELK-1"
c.write("coil", 0, "bool", True)
```

In Python `read()` and `write()` take the table, the address and the type, and `length`, `word_order` and `byte_order` where the type needs them. A read returns a `bool`, an `int` (exact for the 64-bit types), a `float` or a `str`, by the type. A write must fit the type exactly: an integer type refuses a fraction or a number outside its range (`ElkError` with `Status.INVALID`, nothing is sent), and a float type rounds.

A write takes a value of the target's type and converts nothing. These are refused with `ELK_ERR_INVALID` before anything is sent:

- an `ELK_S32` value for a U16 point;
- text longer than `2 * length` bytes;
- a non-bool for a coil.

Only coils and holding registers can be written. A coil or discrete input reads as `ELK_TYPE_BOOL` whatever `type` says. A read never waits for a change; it returns what the server holds now.

### Blocks and raw registers

`count` is zero in a zeroed target, which means one value. To move a block we set it, and pass an array of that many values: one request reads or writes them all. The type says what each value is, so a block of raw registers is a block of `ELK_TYPE_U16`, and a block of bits is a block of `ELK_TYPE_BOOL`.

```c
elk_target_t block = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .count = 4 };
elk_value_t  regs[4];

elk_client_read(c, &block, regs);		/* function code 03: regs[i].value.as_u16 */
block.type  = ELK_TYPE_F32;
block.count = 2;
elk_client_write(c, &block, (elk_value_t[]){ ELK_F32(1.5f), ELK_F32(2.5f) });	/* function code 16, four registers */
```

```python
print(c.read("holding", 0, "u16", count=4))              # [100, 101, 102, 103], the raw registers
print(c.read("coil", 0, "bool", count=8))                # eight bits
c.write("holding", 20, "f32", [1.5, 2.5])                # one write of four registers
c.write("holding", 30, "u16", [0x41C8, 0x0000])          # raw registers, as they are
```

A request takes at most 125 registers or 2000 bits to read and 123 registers or 1968 bits to write, counting the registers of every value. A larger count, a string with `count` above 1, and a block over an MQTT client or a remote are refused with `ELK_ERR_INVALID` before anything is sent. The calls [below](#one-request-per-function-code) cover the function codes beyond reading and writing values.

An MQTT broker is read and written with the same two calls, but its rules differ (topics, retained messages, subscriptions). They have [a page of their own](library-mqtt-client.md).

### Floats, 32-bit and 64-bit integers and text

Registers are raw 16-bit values. @ref elk_modbus_registers_to_value "elk_modbus_registers_to_value()" and @ref elk_modbus_value_to_registers "elk_modbus_value_to_registers()" turn them into an @ref elk_value_t and back. They use the same encoding the simulator uses for its points, in any of the four layouts of a 32-bit value: `ABCD` is `ELK_WORDS_HIGH_FIRST` with `ELK_BYTES_BIG`, `CDAB` is `ELK_WORDS_LOW_FIRST` with `ELK_BYTES_BIG`, and `BADC` and `DCBA` use `ELK_BYTES_LITTLE` (the table is at @ref elk_point_t).

They are what libmodbus calls `modbus_get_float_abcd()` and friends, for every type and order. They need no client and no context.

```c
uint16_t    regs[2];
elk_value_t temperature = { 0 };
elk_value_t setpoint = ELK_F32(25.0f);
size_t      count = 2;

elk_target_t raw = { .device = ELK_MODBUS_UNIT(1), .ids[0] = ELK_MODBUS_POINT(ELK_MODBUS_HOLDING, 0), .type = ELK_TYPE_U16, .count = 2 };
elk_value_t  words[2];

elk_client_read(c, &raw, words);
regs[0] = words[0].value.as_u16;
regs[1] = words[1].value.as_u16;
elk_modbus_registers_to_value(regs, 2, ELK_TYPE_F32, ELK_WORDS_LOW_FIRST, ELK_BYTES_BIG, &temperature);
/* temperature.value.as_f32 */

elk_modbus_value_to_registers(&setpoint, ELK_WORDS_LOW_FIRST, ELK_BYTES_BIG, regs, &count);
raw.ids[0].protocol = ELK_PROTOCOL_MODBUS;
raw.ids[0].address = 20;
elk_client_write(c, &raw, (elk_value_t[]){ ELK_U16(regs[0]), ELK_U16(regs[1]) });
```

```python
regs = c.read("holding", 0, "u16", count=2)
temperature = elk.registers_to_value(regs, "f32", word_order="low-first")   # 25.0
c.write("holding", 20, "u16", elk.value_to_registers(25.0, "f32", word_order="low-first"))
print(elk.registers_to_text(c.read("holding", 40, "u16", count=8)))
```

In Python \ref elk::core::registers_to_value "registers_to_value()" and \ref elk::core::value_to_registers "value_to_registers()" do this for every type and order (`ABCD` is `high-first` with `big`, `CDAB` is `low-first` with `big`, `BADC` and `DCBA` use `little`), and \ref elk::core::registers_to_text "registers_to_text()" and \ref elk::core::text_to_registers "text_to_registers()" do it for ASCII text.

The value keeps its own type. A 64-bit integer is exact (`value.as_u64`, `value.as_s64`) and a float keeps its bit pattern. Nothing is converted, clamped or rounded on the way (the Python helpers do clamp and round).

Text is the same two calls with `ELK_TYPE_STRING`: two ASCII characters per register, read into the buffer of `text` and `text_capacity`, and written from `text` into as many registers as `count` says.

The only failures are `ELK_ERR_INVALID` (a NULL argument, a type with no register encoding, an unknown order, too few registers, text that does not fit) and, for a text read, `ELK_ERR_NOMEM` when the buffer was too small. There is no error message to read.

### One request per function code

Every function code beyond those goes through one call, @ref elk_modbus_request "elk_modbus_request()", whose @ref elk_modbus_request_t "elk_modbus_request_t" names the kind and holds that kind's arguments and outputs in `payload`. Here is every kind, with the function code it sends. @ref elk_client_read "elk_client_read()" and @ref elk_client_write "elk_client_write()" pick theirs from the table and the count: 01 to 04 to read, 05 and 06 for one coil or register, 15 and 16 for a block.

| Kind (`ELK_MODBUS_REQUEST_...`) | Function code | Python |
|---|---|---|
| `MASK_WRITE_REGISTER` (`payload.mask_write_register`) | 22 | `mask_write_register(address, and_mask, or_mask)` |
| `READ_WRITE_REGISTERS` (`payload.read_write_registers`) | 23 | `read_write_registers(read_address, read_count, write_address, values)` |
| `READ_EXCEPTION_STATUS` (`payload.read_exception_status`) | 07 | `read_exception_status()` |
| `DIAGNOSTICS` (`payload.diagnostics`) | 08 | `diagnostics(sub_function, data=b"")` |
| `GET_COMM_EVENT_COUNTER` (`payload.get_comm_event_counter`) | 0B | `get_comm_event_counter()` |
| `GET_COMM_EVENT_LOG` (`payload.get_comm_event_log`) | 0C | `get_comm_event_log()` |
| `REPORT_SERVER_ID` (`payload.report_server_id`) | 11 | `report_server_id()` |
| `READ_FILE_RECORDS` (`payload.file_records`) | 14 | `read_file_records([(file, record, length), ...])` |
| `WRITE_FILE_RECORDS` (`payload.file_records`) | 21 (0x15) | `write_file_records([(file, record, values), ...])` |
| `READ_FIFO` (`payload.read_fifo`) | 24 (0x18) | `read_fifo(address)` |
| `CANOPEN` (`payload.canopen`) | 43 (MEI 13) | `canopen_request(request)` |
| `READ_DEVICE_IDENTIFICATION` (`payload.read_device_identification`) | 43 (MEI 14, any read code, follows up "more") | `read_device_identification(read_code=1, object_id=0)` |
| `RAW` (`payload.raw`) | any, including user-defined codes | `request(function_code, data=b"")` |

In Python `read_device_identification()` follows up a server that says more objects follow, so a device with many objects is read completely, and a failure of the CANopen service raises \ref elk::core::ModbusException "ModbusException" with `code == 255` and the failure bytes in `.data`:

```python
print(c.read_file_records([(1, 0, 2), (1, 4, 1)]))     # [[10, 11], [14]]
print(c.read_fifo(100))                                  # [4660, 22136, 42]
print(c.read_device_identification(3).objects)           # every object, however many replies it took
```

The quantities are the protocol's limits: 2000 bits or 125 registers per read, 1968 coils or 123 registers per write. A call over the limit fails with `ELK_ERR_INVALID` before anything is sent.

The client checks the reply. A write must echo its request, a read must return the number of values asked for, and every kind but `RAW` checks the lengths and echoes of its reply. Otherwise the call fails with `ELK_ERR_FRAME`.

## More client options

The options above are enough for a plain TCP server. The rest of this section covers a serial bus, a host name, a stalled reply and TLS.

### RS-485

For an RS-485 bus, `rs485.mode` is one of three values:

- `ELK_RS485_OFF` (the default).
- `ELK_RS485_KERNEL`, which asks the serial driver to toggle RTS around each transmission. A driver that cannot do it fails the first call with `ELK_ERR_IO` and a message naming the device.
- `ELK_RS485_RTS`, where the client toggles RTS itself (see [RS-485](../transports/transport-rtu.md#rs-485)).

Any other mode with `rs485.mode` set is refused with `ELK_ERR_INVALID`.

The delays are 0 to 100000 microseconds. In the `RTS` mode they are exact, and the reply timeout starts when RTS has been released, not when the request was written, so a slow baud rate does not eat it.

`rs485.set_rts` replaces the RTS line, as described for [servers](library-serve.md#rs-485-from-code). It works only with `ELK_RS485_RTS` and gives `ELK_ERR_INVALID` otherwise. The client calls it on the thread that makes the call (or steps the remote), and it must not block.

### Host names

`address` is an IP literal or a host name (letters, digits, `-`, `_` and `.`). IP literals are never resolved. A name is resolved with `getaddrinfo` at connect time, not when the client is opened, and again on every reconnect, so a changed address is picked up.

IPv4 and IPv6 addresses are both used. The client tries them in the resolver's order, gives each an equal share of what is left of `timeout_ms`, and the first that accepts the connection wins.

Resolution blocks the calling thread for as long as the system resolver takes. That is its own timeout, which `timeout_ms` cannot cut short, and the time it takes counts against the deadline. A name that does not resolve fails the connecting call with `ELK_ERR_IO` (`cannot resolve host 'NAME'`).

### Byte timeout

In Python these are `byte_timeout_ms=50` and `tls=True` with `tls_ca_certificate`, `tls_certificate`, `tls_private_key`, `tls_server_name` and `tls_verify`; a timeout is `Status.TIMEOUT`, and a library built without TLS raises `ElkError` with `Status.UNSUPPORTED`.

`timeout_ms` bounds the whole wait for a reply. `byte_timeout_ms` (0 = off, the default) additionally bounds the silence inside a reply on the stream modes: TCP, RTU and ASCII over TCP, serial lines and TLS.

Once the first byte of a reply has arrived, a gap longer than `byte_timeout_ms` before the next byte fails the call with `ELK_ERR_TIMEOUT` (`reply from unit N stalled: no byte for N ms`), without waiting for `timeout_ms`.

It never applies before the first byte, because a slow device is `timeout_ms`'s business. It does not apply to the UDP modes either, where a reply is one datagram. It is a timeout like any other: the connection is closed, and the call is retried when `retries` allows.

### TLS

We set `link.tcp.tls.enabled` to talk Modbus TCP over TLS. The link is `ELK_LINK_TCP`, with MBAP framing, or with `ELK_FRAMING_MQTT` for a broker, and port 0 then means 802 (8883 for MQTT). The handshake runs when the connection is made, within `timeout_ms`, and verifies the server by default:

```c
elk_client_options_t o = { 0 };
o.link.tcp.tls.enabled        = true;
o.link.tcp.port                = 802;
o.link.tcp.address             = "plc.example";          /* also the name the certificate must carry (and the SNI) */
o.link.tcp.tls.ca_certificate = "ca.pem";              /* the CA that signed the server certificate */
o.link.tcp.tls.certificate    = "client.pem";           /* only when the server requires a client certificate */
o.link.tcp.tls.private_key    = "client.key";           /* NULL when the key is in `tls.certificate` */
```

| Field | Meaning |
|---|---|
| `tls.ca_certificate` | PEM file of the trusted CA(s); NULL uses the system trust store |
| `tls.certificate`, `tls.private_key` | the client certificate and key to present (mutual TLS) |
| `tls.server_name` | the name the server certificate must carry, also sent as SNI; NULL uses `address`. An IP literal is checked against the certificate's IP addresses |
| `tls.insecure` | false by default (the server is verified); true accepts any certificate and any name (no protection against an impostor) |

TLS 1.2 and 1.3 are used.

A failed handshake fails the connecting call with `ELK_ERR_IO` and a message such as `TLS handshake with 127.0.0.1:802 failed: ... certificate verify failed (hostname mismatch)`. The causes are an untrusted or expired certificate, a name that does not match, or a server that speaks plain Modbus.

When the server requires a certificate and the client has none, TLS 1.3 reports it on the first read, so the failure comes with that call. Bad or missing files make @ref elk_client_open "elk_client_open()" fail. A library built without TLS (`WITH_TLS=0`, and every Windows build) fails the open with `ELK_ERR_UNSUPPORTED`.

## Diagnostics, logs, files, FIFOs, CANopen and identification

The rarer function codes are kinds of @ref elk_modbus_request "elk_modbus_request()" too. The ones that return data fill buffers we pass in (an `out_capacity`, `events_capacity`, `values_capacity` or `reply_capacity`) and report the size in a `..._size` member of the same payload.

```c
elk_modbus_request_t r = { .unit = 1, .kind = ELK_MODBUS_REQUEST_READ_EXCEPTION_STATUS };
elk_modbus_request(c, &r);                                               /* FC 07 */
uint8_t status = r.payload.read_exception_status.status;

uint8_t data[250];
r = (elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_DIAGNOSTICS,    /* FC 08: echo */
    .payload.diagnostics = { .sub_function = 0x0000, .data = (uint8_t[]){ 0x12, 0x34 }, .data_size = 2,
                             .out = data, .out_capacity = sizeof(data) } };
elk_modbus_request(c, &r);                                               /* r.payload.diagnostics.out_size bytes */

r = (elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_GET_COMM_EVENT_COUNTER };
elk_modbus_request(c, &r);                                               /* FC 0B: .status, .event_count */

uint8_t log[64];
r = (elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_GET_COMM_EVENT_LOG,
    .payload.get_comm_event_log = { .events = log, .events_capacity = sizeof(log) } };
elk_modbus_request(c, &r);                                               /* FC 0C: .status, .event_count, .message_count, .events_size */

r = (elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_REPORT_SERVER_ID,
    .payload.report_server_id = { .out = data, .out_capacity = sizeof(data) } };
elk_modbus_request(c, &r);                                               /* FC 11: .out_size */

uint16_t a[2], b[1];
elk_modbus_client_file_record_t reads[] = { { 1, 0, 2, a }, { 1, 4, 1, b } };    /* FC 14, one reply */
r = (elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_READ_FILE_RECORDS,
    .payload.file_records = { reads, 2 } };
elk_modbus_request(c, &r);
r.kind = ELK_MODBUS_REQUEST_WRITE_FILE_RECORDS;                          /* FC 15 */
r.payload.file_records.count = 1;
elk_modbus_request(c, &r);

uint16_t fifo[31];
r = (elk_modbus_request_t){ .unit = 1, .kind = ELK_MODBUS_REQUEST_READ_FIFO,
    .payload.read_fifo = { .address = 100, .values = fifo, .values_capacity = 31 } };
elk_modbus_request(c, &r);                                               /* FC 18: .count values */
```

A few details for each of them:

- **FC 08** returns the data after the sub-function, and checks that the server echoed the sub-function (`ELK_ERR_FRAME` otherwise). The data of sub-function `0x0000` is echoed back and may be longer than 2 bytes; the stream framing of the RTU modes allows for that.
- **FC 11** returns the device specific report as bytes. For an elk device that is the server id, the run indicator (`0xFF` on) and the additional data.
- **FC 14 and 15** take an array of @ref elk_modbus_client_file_record_t "elk_modbus_client_file_record_t": file, first record, number of records, and a buffer of that many 16-bit values (filled by a read, written by a write). A read accepts up to 35 sub-requests and returns all values in one reply. A write must fit the 251 bytes of a request and is all or nothing.
- **FC 24** returns at most 31 values.
- **FC 43/13 (CANopen)**: kind `CANOPEN` sends the raw request bytes after `2B 0D` and returns the raw reply bytes after `2B 0D`. The request holds the control byte, reserved 0, optional network id and data type, node, index, subindex, start, count and write data. The CANopen payload is ours to build and decode.
  A failure of the CANopen service (`AB FF len 0D AE|CE ...`, for example an object that does not exist) is an `ELK_ERR_MODBUS_EXCEPTION` with @ref elk_modbus_last_exception "elk_modbus_last_exception()" `0xFF`. The reply buffer then holds `FF len 0D AE|CE payload`, so we can read the failure code. See [CANopen general reference](../modbus/fc2b-0d-canopen-general-reference.md).
- **FC 43/14 (identification)**: kind `READ_DEVICE_IDENTIFICATION` takes the read code (1 basic, 2 regular, 3 extended, 4 one object) and the first object id. It repeats the request while the server says more objects follow, so a device with many or large objects is read completely into one buffer of `[id][length][value]` triples, together with the conformity level. A reply that does not make progress (a next object that is not after the last one returned) fails with `ELK_ERR_FRAME` instead of looping.

In every kind, a Modbus exception is `ELK_ERR_MODBUS_EXCEPTION` with the code in @ref elk_modbus_last_exception "elk_modbus_last_exception()", as for the other calls.

## Errors

| Result | Meaning |
|---|---|
| `ELK_ERR_MODBUS_EXCEPTION` | the server answered with a Modbus exception; the code is @ref elk_modbus_last_exception "elk_modbus_last_exception()" |
| `ELK_ERR_TIMEOUT` | no reply within `timeout_ms`, after `retries` further attempts |
| `ELK_ERR_IO` | connecting, sending or receiving failed, or the server closed the connection |
| `ELK_ERR_FRAME` | a malformed reply, or one that does not answer the request |
| `ELK_ERR_INVALID` | a bad argument; nothing was sent |

```c
holding.ids[0].protocol = ELK_PROTOCOL_MODBUS;
holding.ids[0].address = 5000;
holding.count = 1;
if (elk_client_read(c, &holding, regs) == ELK_ERR_MODBUS_EXCEPTION)
	printf("exception %u\n", elk_modbus_last_exception(c));   /* 2: illegal data address */
```

```python
try:
    c.read("holding", 5000, "u16", count=1)
except elk.ModbusException as e:
    print("exception", e.code)                   # 2: illegal data address
except elk.ElkError as e:
    print(e.status, e)                           # Status.TIMEOUT, ...
```

In Python a Modbus exception raises \ref elk::core::ModbusException "ModbusException", a subclass of \ref elk::core::ElkError "ElkError", with the exception code in `.code`; everything else is an `ElkError` whose `status` is `Status.TIMEOUT`, `Status.IO`, `Status.FRAME` or `Status.INVALID`, the same causes as the table.

A timeout is the only error that is retried. A request that timed out may still have reached the server, so a retried write can be applied twice. We keep `retries` at 0 for writes that must not repeat. A Modbus exception is an answer, and it leaves the connection usable.

## Connections

A stream connection (TCP, RTU or ASCII over TCP, serial) is made by the first call. After an `ELK_ERR_IO` or a timeout the client has closed it, and the next call connects again. A server that restarted is therefore picked up without any code of ours, although the call that found the connection dead still fails.

UDP has no connection. A stale reply is told apart by its transaction id in Modbus UDP, and discarded before each request in the RTU and ASCII UDP modes.

In the RTU and ASCII modes unit 0 is the broadcast address: the frame is sent, nothing is awaited and the call returns `ELK_OK`. Only writes are meaningful there, and the servers answer none.

## Threads and the server

A client may be used from any thread, but one thread at a time (the Python `Client` takes its own lock per call, so threads may share one, though it handles one request at a time). To talk in parallel, we use one client per thread. Logging stays process-wide.

A call blocks the calling thread until the reply or the deadline. So a client must not run on the thread that steps a server in the same process, because the server would never get to answer. We run the server with @ref elk_run "elk_run()" on its own thread, stopped with the thread-safe @ref elk_stop "elk_stop()", or we talk to a server in another process.

In Python the pattern is a server on its background thread and a client on the test's thread:

```python
with elk.Context() as ctx:
    dev = ctx.add_device(1)
    dev.add_point("holding", 0, "u16", 1234)
    dev.add_endpoint("main")
    with ctx.serve(name="main", port=0).start() as endpoint:   # steps on a background thread
        with elk.Client(port=endpoint.port) as c:
            assert c.read("holding", 0, "u16", count=1) == [1234]
```

## A complete example

[examples/client_function_code.c](https://github.com/BolvicBolvicovic/elk/blob/main/examples/client_function_code.c) runs a server with a vendor function code on a thread and calls it from a client. `make lib-check` builds and runs it against both libraries. It is walked through in [user-defined function codes](../modbus/user-defined-function-codes.md#calling-a-user-defined-code-with-the-elk-client). The client is also what the [Python client](library-client.md) wraps.

## Where next

The client is the other end of everything this chapter served. Choose the page by what you want to talk to:

- [Talking to an MQTT broker from C and Python](library-mqtt-client.md) for the same client against a broker.
- [Using elk in an asyncio program](../python/python-asyncio.md) to use `AsyncClient`, and [Testing with pytest or unittest](../python/python-testing.md) to use a Client and a server in one test.
- [User-defined function codes](../modbus/user-defined-function-codes.md#calling-a-user-defined-code-with-the-elk-client) for `request()` with a vendor code.
- \ref core.py "Python API reference"
- [Serving and stepping](library-serve.md) for the server side, and [lifetimes](library-lifetimes.md) for who owns what.
- [Exception codes](../modbus/exceptions.md) for what the server can answer.
