# `(device (function ...))`

Declares a named entry point of the device: how it answers a function code that elk does not implement, such as the vendor codes of commercial PLCs and meters, or a publish at a command topic.

## Syntax

```scheme
(function "NAME"
  (id (modbus CODE) (mqtt "/topic"))                ; one or both
  (on (modbus "HEX PREFIX") STATEMENT... ACTION)   ; repeatable, up to 16 cases
  (on (mqtt "PAYLOAD PREFIX") STATEMENT... ACTION)
  ...)
```

## Default

none: undefined function codes get exception 01 (illegal function)

## Valid in

- `(device ...)`

## Behaviour

A function is declared once, with its address in each protocol in `(id ...)` and one `(on ...)` case per
request it answers. Like a [point](../points/point.md), it names the protocols that reach it: `(modbus CODE)`,
`(mqtt "/topic")` or both, each with at least one case. A case answers one protocol, so it has one selector.

The Modbus specification reserves 65-72 and 100-110 for user-defined codes, but any code 1-127 that
elk does not implement is allowed, because real products use others too.

- The name is the string right after `function`: lowercase letters, digits and `-`, up to 63
  characters. It is required, unique on the device and appears in `--check` and `elk_device_info()`.
- `CODE` is 1-127 and must not be a code elk implements (01-08, 0B, 0C, 0F, 10, 11, 14-18 and
  2B). It is unique on the device. At most 8 functions per device.
- A request is matched against the cases in the order written. A case matches when the request data
  (the bytes after the function code) starts with its prefix; the first match answers. `""` matches
  every request. The prefix is up to 16 bytes.
- A request that matches no case gets exception 03 (illegal data value).
- Hex strings (`"01 0A FF"`) take two digits per byte, upper or lower case; spaces between bytes are
  allowed and `""` is the empty string.
- A function needs at least one `(on ...)` case. There is no shorthand for a case that matches every
  request: write `(on (modbus "") ACTION)`.

The actions are listed in [function actions](function-actions.md).

Between the selector and the action a case can carry [statements](../machines/statements.md), the ones a
[point action](../actions/index.md) uses: `set!` on a [point](../machines/points.md) such as `(set! (coil 0) #t)`,
`when`, `unless` and the remote statements. They run
in the order written once the case matched and before the response is built, so a `registers` response
reads what they wrote. The last form of a case is always the response, and it is written once. The
statements run like those of an `on-write` action: writes freeze like a client write, no point
callbacks, actions or machine handlers run for them, and `self` is not available (a function has no
point). A statement that fails (a division by zero, for example) answers exception 04 and the response
is not built. A point a [machine](../machines/machine.md) drives cannot be a `set!` target. A case with
statements and a [fault](../faults/fault.md) that drops or delays the request run the statements first: the fault
decides after the function answered, like for any other request.

Functions go through the same processing as the built-in function codes: the device tick, the
diagnostic counters of FC 08/0x0B/0x0C, [metrics](../../observability/http-endpoint.md), listen-only mode and
[faults](../faults/fault.md) (a `delay`, `drop`, `error`, `corrupt` or `restart` fault applies to
a request to a function like any other). A `sensor-disconnect` fault changes only FC 02 and 04 reads,
not functions. See [Modbus support](../../modbus/function-codes.md).

The cases are the config's way to answer a function without code; a C or Python program declares it
with a callback instead: see [functions](../../modbus/user-defined-function-codes.md#programmable-from-c-and-python). `elk_device_info()` lists both kinds.

`(function-code CODE "NAME" ...)`, the earlier form, was replaced: the code moved into `(id (modbus CODE))`, each
case's prefix into `(modbus "HEX")` and a bare action became `(on (modbus "") ACTION)`.

**Over MQTT.** With `(mqtt "/topic")` a publish at the device's [MQTT prefix](id.md) and that topic calls the function
on an [MQTT broker](../endpoint/mqtt.md), and through a [publisher remote](../remote/mqtt.md) with `(subscribe #t)`, under its `address:port` root. A case `(on (mqtt "TEXT") ...)` matches when the payload starts
with `TEXT` (at most 16 bytes, `""` matches every publish), and its action is one of:

- `(reply "TEXT")`: the text, at most 252 bytes, not hex;
- `(echo)`: the payload of the call, if it is at most 252 bytes;
- `(no-response)`.

The reply is published at `<topic>/response` (so `plant/reset/response`), at the QoS of the call and not
retained; every client subscribed there receives it, as MQTT 3.1.1 has no way to answer only the caller (an MQTT 5 call with a Response Topic is answered there instead, with its Correlation Data).
A publish no case matches, a failed statement, or a `drop`, `error` or `sensor-disconnect`
[fault](../faults/fault.md) publishes nothing; a `corrupt` fault damages the reply, a `delay` holds back
only the acknowledgement of the call. The call itself is relayed to the subscribers of its topic like any
message, and is never kept as a retained one.

## Errors

- `function code N (0xNN) is implemented by elk and cannot be redefined`: pick a code that is not one of 01-08, 0B, 0C, 0F, 10, 11, 14-18, 2B.
- `expected (function "NAME" (id (modbus CODE)) (on (modbus "HEX") ACTION)...) with the name in double quotes`: the name is a string right after `function`.
- `the name 'X' must be 1 to 63 lowercase letters, digits or '-'`: rename the function.
- `needs an (id (modbus CODE))`: give the function code Modbus clients call it by, or an `(mqtt "/topic")`.
- `every protocol of the (id ...) needs an (on ...) case` / `the (id ...) of the function has no (mqtt ...)`: match the cases to the ids.
- `a case answers one protocol`: write one case per protocol.
- `an (mqtt ...) case answers (reply "TEXT"), (echo) or (no-response)`: `exception` and `registers` are Modbus responses.
- `a function with that MQTT topic is already defined on this device`: one function per topic.
- `expected (modbus CODE) with a function code between 1 and 127`: `CODE` is a whole number from 1 to 127, not a table address.
- `needs at least one (on (modbus "HEX") ACTION)`: a function needs an action.
- `expected (on (modbus "HEX PREFIX") ACTION)` / `expected a selector such as (modbus "HEX PREFIX") before the action`: each case names the request it answers before its action.
- `the (modbus ...) selector is given twice`: one selector per protocol in a case.
- `a function with that name is already defined on this device` / `a function with that Modbus function code is already defined on this device`: declare each name and each code once per device; put several cases in one `(function ...)`.
- `too many functions on one device (max 8)`: remove a function or move it to another device.
- `the response (reply ...) must be the last form of the case`: a case has one response, written after its statements.
- `device 'D': function 'NAME' case N: ...`: a statement is invalid, for example it names a point that is not configured.
- `function 'NAME' case N: set! target ... is driven by a machine`: write a point no machine drives.
- `too many cases (max 16)`: merge or remove `(on ...)` cases.
- `"..." is not a list of hex bytes (two digits ...)`: a `reply` or `modbus` string has an odd digit count or a non-hex character.
- `too many bytes (max 252)` / `(max 16)`: a `reply` holds at most 252 bytes, a `modbus` prefix 16.
- `function-code was replaced by (function "NAME" ...)`: write the new form above.

## Examples

```scheme
(device "device-1"
  (id (modbus 1))
  (point "status" (id (modbus (holding 0))) (count 2) (static 7))
  (function "vendor-info"
    (id (modbus #x41))
    (on (modbus "01") (reply "04 56 45 4E 44"))   ; request 41 01 -> 41 04 56 45 4E 44
    (on (modbus "02") (registers holding 0 2))    ; request 41 02 -> 41 04 00 07 00 07
    (on (modbus "03") (echo)))
  (function "fc-64"
    (id (modbus #x64))
    (on (modbus "7E") (no-response))
    (on (modbus "") (exception 4))))              ; any other request -> exception 04

(device "device-2"
  (id (modbus 2))
  (point "alarm" (id (modbus (coil 0))) (static #f))
  (point "counter" (id (modbus (holding 0))) (static 0))
  (function "trip"
    (id (modbus #x42))
    (on (modbus "01")
        (set! (coil 0) #t)
        (set! (holding 0) (+ (holding 0) 1))
        (registers holding 0 1))))               ; request 42 01 sets the alarm, then answers the counter
```

Over MQTT:

```scheme
(device "pump"
  (id (modbus 1) (mqtt "/pump"))
  (point "count" (id (modbus (holding 0))) (static 0))
  (function "reset"
    (id (mqtt "/reset"))
    (on (mqtt "now") (set! (holding 0) 0) (reply "done"))))   ; publish "now" at pump/reset -> "done" at pump/reset/response
```

## See also

- [function actions](function-actions.md)
- [Modbus support](../../modbus/function-codes.md)
