# Diagnostics (0x08)

Function code 0x08 runs a diagnostics sub-function: echo test, counters, listen-only mode and restart.

## Syntax

```text
Request:   08 | sub-function (2) | data (2 x N)
Response:  08 | sub-function (2) | data (2 x N)
Exception: 88 | code (1)
```

## Valid in

- all transports
- every device

## Behaviour

The Modbus specification defines FC 08 for serial lines only; elk exposes it on every transport.
The sub-functions are listed below. All state is per
device and lives only while the simulator runs; there are no config fields for it.

- A request shorter than 3 bytes is rejected with exception 03. An unknown sub-function in a longer
  request is rejected with exception 01, including the vendor sub-functions `0x0013` and `0x0015`.
- Every supported sub-function except `0x0000` takes exactly 5 bytes (function code, sub-function and
  one data word); other lengths are exception 03. The data word is reserved and must be `0x0000`
  (exception 03 otherwise), except for `0x0001`, which also accepts `0xFF00`. `0x0003` is recognized
  but always answered with exception 03.
- Counter responses are 5 bytes and fit the normal PDU buffer.
- Sub-function `0x0004` (Listen Only) and a Restart Communications request received while listen-only
  produce no response at all: the transport sends nothing. While listen-only, requests are still
  counted for the bus and slave message counts (`0x000B`, `0x000E`) but are not processed.

### How the counters work

- The shared message counter (`0x000B`, `0x000E`, and the message count of
  [Get Com Event Log (0x0C)](fc0c-get-com-event-log.md)) goes up once for every request PDU delivered to a
  device, including requests ignored in listen-only mode, exceptions and FC 08, 0x0B and 0x0C
  requests. It wraps at 65536.
- The communication event counter of 0x0B and 0x0C has its own rule: successful completions only,
  excluding 0x0B, 0x0C and all Restart Communications requests. It is reset by either Restart
  Communications data value but not by Clear Counters (`0x000A`).
- `0x0001` (both data values) and `0x000A` reset the message counter with the other FC 08 diagnostic
  counters.
- A sent injected exception replaces the accounting of the real result: it counts as one exception
  (busy or NAK according to the injected code) and not as a successful completion.
- All FC 08 counters start at 0 and wrap at 65536. The no-response counter (`0x000F`) also goes up
  when a drop or disconnect fault suppresses a response.

### The sub-functions

Sub-functions 0x0013 and 0x0015 and other vendor values answer exception 01.

### Return Query Data (0x0000)

Diagnostics sub-function 0x0000 echoes the request: a loopback test of the connection.

```text
Request:   08 | 0000 | data (2 x N)
Response:  08 | 0000 | the same data
```

- Echoes the request PDU unchanged.
- The request is at least 5 bytes with an even-length data field (an odd total PDU length); an even
  total length is exception 03.
- `elk --health` uses this request to test a running server.

Errors: 03 the request is shorter than 5 bytes or has an even total length.

```text
request:   08 0000 1234
response:  08 0000 1234
```

### Restart Communications Option (0x0001)

Diagnostics sub-function 0x0001 clears the diagnostic counters and leaves listen-only mode.

```text
Request:   08 | 0001 | 0000 or FF00
Response:  08 | 0001 | the same data      (no response while listen-only)
```

- The data word must be `0x0000` or `0xFF00`, otherwise exception 03.
- Both values clear all FC 08 diagnostic counters, the diagnostic register and the communication
  event counter of 0x0B and 0x0C, and exit listen-only mode. The request is then echoed.
- `0xFF00` also clears the event log of [Get Com Event Log (0x0C)](fc0c-get-com-event-log.md);
  `0x0000` leaves the log intact.
- A restart received while the device is listen-only is processed but answered with silence.
- Restart Communications requests do not count as successful completions in the event log.

Errors: 03 the data word is not `0x0000` or `0xFF00`, or the request is not 5 bytes long.

```text
request:   08 0001 FF00
response:  08 0001 FF00
```

### Return Diagnostic Register (0x0002)

Diagnostics sub-function 0x0002 returns the 16-bit diagnostic register of the device.

```text
Request:   08 | 0002 | 0000
Response:  08 | 0002 | register (2)
```

- The register is 0 by default. No supported sub-function sets a bit in it, and bit `0x0001`
  (character overrun) is never set.
- The register is cleared by Clear Counters (0x000A) and by Restart
  Communications.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 0002 0000
response:  08 0002 0000
```

### Change ASCII Input Delimiter (0x0003)

Diagnostics sub-function 0x0003 is recognized but always refused, so the end-of-message character of Modbus ASCII stays `CR LF`.

```text
Request:   08 | 0003 | delimiter (2)
Response:  88 | 03
```

- Always rejected with exception 03, whatever the data word or the request length.
- The end-of-message character is a per-port setting, not per-device state; ASCII framing is fixed at
  `CR LF`.

Errors: 03 always.

```text
request:   08 0003 0A00
response:  88 03
```

### Force Listen Only Mode (0x0004)

Diagnostics sub-function 0x0004 puts the device in listen-only mode: it stops answering until it is restarted.

```text
Request:   08 | 0004 | 0000
Response:  none
```

- The device enters listen-only mode and sends no response to this request.
- Until a Restart Communications request (0x0001, data `0x0000`
  or `0xFF00`), every other request to that device is ignored before PDU processing. The message
  counters (`0x000B`, `0x000E`) still go up for each monitored request; the event counter, the device
  state and the responses do not change.
- The no-response counter (`0x000F`) goes up for each ignored request, including this one. Bad RTU
  frames still go up the communication error counter (`0x000C`).
- Listen-only is per device and is not cleared by faults or by a `restart` fault.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 0004 0000
response:  (none)
```

### Clear Counters and Diagnostic Register (0x000A)

Diagnostics sub-function 0x000A resets the FC 08 counters and the diagnostic register.

```text
Request:   08 | 000A | 0000
Response:  08 | 000A | 0000     an echo
```

- Echoes the request and clears the FC 08 diagnostic counters and the diagnostic register.
- It does not clear the communication event counter or the event log of 0x0B and 0x0C, and it does
  not leave listen-only mode. Like every request except a restart, it is ignored while the device is
  listen-only.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 000A 0000
response:  08 000A 0000
```

### Return Bus Message Count (0x000B)

Diagnostics sub-function 0x000B returns how many requests the device has received.

```text
Request:   08 | 000B | 0000
Response:  08 | 000B | count (2)
```

- Returns the per-device message counter, including the counter-read request itself.
- It goes up once for every request PDU delivered to the device, including exceptions and requests
  ignored in listen-only mode, and wraps at 65536.
- Return Slave Message Count (0x000E) returns the same value.
- Reset by 0x0001 and 0x000A.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 000B 0000
response:  08 000B 0001
```

```python
print(client.diag_read_bus_message_count().message)
```

### Return Bus Communication Error Count (0x000C)

Diagnostics sub-function 0x000C returns how many damaged frames were discarded.

```text
Request:   08 | 000C | 0000
Response:  08 | 000C | count (2)
```

- Goes up by one on every device each time a frame is discarded: a bad CRC or an invalid RTU frame,
  or a malformed, bad-LRC or timed-out ASCII frame.
- In `rtu-udp` and `ascii-udp` a rejected datagram counts once (RTU: 4 to 256 bytes; ASCII: any
  datagram that is not empty or oversized). MBAP (`tcp`, `udp`) has no bus framing errors.
- Exception responses do not count. The counter starts at 0.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 000C 0000
response:  08 000C 0000
```

### Return Bus Exception Error Count (0x000D)

Diagnostics sub-function 0x000D returns how many exception responses the device has sent.

```text
Request:   08 | 000D | 0000
Response:  08 | 000D | count (2)
```

- Goes up for every exception response that is actually sent: address errors, value errors and
  injected `error` faults. The counter starts at 0.
- A real exception that a `drop` fault suppresses still counts; an injected exception that is
  suppressed only goes up the no-response counter.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 000D 0000
response:  08 000D 0000
```

### Return Slave Message Count (0x000E)

Diagnostics sub-function 0x000E returns how many requests were addressed to the device. It is the same value as sub-function 0x000B.

```text
Request:   08 | 000E | 0000
Response:  08 | 000E | count (2)
```

- The same per-device `message_count` as Return Bus Message Count (0x000B).

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 000E 0000
response:  08 000E 0001
```

### Return Slave No Response Count (0x000F)

Diagnostics sub-function 0x000F returns how many requests the device did not answer.

```text
Request:   08 | 000F | 0000
Response:  08 | 000F | count (2)
```

- Goes up whenever a response is suppressed by listen-only mode, a configured `drop` fault, or a
  `disconnect` fault (which implies a drop). The request that enters listen-only mode and a silent
  restart count too. The counter starts at 0.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 000F 0000
response:  08 000F 0000
```

### Return Slave NAK Count (0x0010)

Diagnostics sub-function 0x0010 returns how many Negative Acknowledge exceptions the device sent.

```text
Request:   08 | 0010 | 0000
Response:  08 | 0010 | count (2)
```

- Goes up for each exception 07 (Negative Acknowledge) response, including injected ones with
  `(fault (kind error) (code 7))`. Otherwise 0.
- The count follows the injected code, not the byte after a `corrupt` flip.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 0010 0000
response:  08 0010 0000
```

### Return Slave Busy Count (0x0011)

Diagnostics sub-function 0x0011 returns how many Device Busy exceptions the device sent.

```text
Request:   08 | 0011 | 0000
Response:  08 | 0011 | count (2)
```

- Goes up for each exception 06 (Device Busy) response, including injected ones with
  `(fault (kind error) (code 6))`. Otherwise 0.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 0011 0000
response:  08 0011 0000
```

### Return Bus Character Overrun Count (0x0012)

Diagnostics sub-function 0x0012 returns the bus character overrun count, which is always 0.

```text
Request:   08 | 0012 | 0000
Response:  08 | 0012 | 0000
```

- Always 0: there is no UART character stream in which an overrun can occur.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 0012 0000
response:  08 0012 0000
```

### Clear Overrun Counter and Flag (0x0014)

Diagnostics sub-function 0x0014 clears the character overrun counter and its flag in the diagnostic register.

```text
Request:   08 | 0014 | 0000
Response:  08 | 0014 | 0000     an echo
```

- The data word must be `0x0000`. The bus character overrun counter and bit `0x0001` of the
  diagnostic register are cleared and the request is echoed. Other counters and bits are unchanged.

Errors: 03 the data word is not `0x0000` or the request is not 5 bytes long.

```text
request:   08 0014 0000
response:  08 0014 0000
```

## Errors

| Code | When |
|---|---|
| 03 | the request is shorter than 3 bytes, has the wrong length for its sub-function, or the data word is not allowed |
| 01 | the sub-function is not supported |

## Examples

Return Query Data echoes the request:

```text
request:   08 0000 1234
response:  08 0000 1234
```

Return Bus Message Count:

```text
request:   08 000B 0000
response:  08 000B 0001
```

```python
print(client.diag_query_data(b"\x12\x34").message)
```

## See also

- [Get Com Event Counter (0x0B)](fc0b-get-com-event-counter.md)
- [Faults on the wire](fault-effects.md)
- From C: @ref elk_modbus_request "elk_modbus_request()" with `ELK_MODBUS_REQUEST_DIAGNOSTICS` ([the client](../library/library-client.md)); from Python: [the Python client](../library/library-client.md)
