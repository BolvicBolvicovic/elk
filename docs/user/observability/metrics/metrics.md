# Metrics

Prometheus metrics served at `/metrics` by the [HTTP endpoint](../http-endpoint.md). Each table lists the series of one area.

Counters start at zero when the server starts. Series with a `unit` label are per configured
device. Notes:

- `elk --health` is a client too: each probe counts as an FC 08 request (`fc="8"`) to the first device.
- The UDP and serial modes have no connections, so the connection metrics stay at 0 there.
- A program that embeds the library can get the same text with @ref elk_endpoint_metrics "elk_endpoint_metrics()" and export
  it itself; see [Observe, shut down, lifetimes and threading](../../library/library-lifetimes.md).

```bash
curl -s http://127.0.0.1:9102/metrics | grep '^elk_device_'
```

## Server

| Series | Type | Meaning |
|---|---|---|
| `elk_info{version="0.0.1",link="tcp",framing="mbap"}` | gauge | Always 1; the version, link and framing of this endpoint. The `version` label is the elk version and `link` and `framing` the `(endpoint (link ...) (modbus ...))` of this endpoint (`tcp` and `mbap` by default). (always present.) |
| `elk_ready` | gauge | 1 while the server accepts requests, as `/readyz`. The value is 1 while the server accepts requests and 0 before it starts, while it stops and while a [restart fault](../../config/endpoint/fault-restart.md) holds the endpoint closed, the same state `/readyz` reports. (always present.) |
| `elk_start_time_seconds` | gauge | Start time of the server, in Unix seconds. Use it to compute the uptime or to detect restarts. (always present.) |

## Requests

| Series | Type | Meaning |
|---|---|---|
| `elk_requests_total{fc="3"}` | counter | Decoded requests by function code. Counts requests to unknown units and broadcasts too. The `fc` label is the function code in decimal. `elk --health` is a client too: each probe counts as an FC 08 request (`fc="8"`) to the first device. (label `fc`.) |
| `elk_responses_total{result="ok"}` | counter | Requests by outcome: ok, exception, none or dropped. `ok`: a normal response was sent. `exception`: an exception response. `none`: no response by protocol (broadcast, unknown RTU or ASCII unit). `dropped`: no response because of a drop or disconnect fault. (label `result`.) |
| `elk_frames_rejected_total` | counter | Frames rejected before they reached a device. Counts a bad CRC or LRC, a malformed frame and an oversized frame. (always present.) |
| `elk_frames_total{direction="received"}` | counter | Transport frames, by direction. Counts every frame the transport hands to the server (`received`) and every reply frame it sends (`sent`), in all modes. A received frame counts before it is validated, so malformed frames count here and in `elk_frames_rejected_total` when they are rejected. A frame the [frame hook](../../library/library-hooks.md) drops is not counted as sent; a received frame counts even when the hook drops it. A reply is counted when it is queued, so a delayed reply counts before it is on the wire. An [endpoint fault](../../library/library-endpoint-faults.md) acts after that: a reply it drops still counts as sent here (see `elk_endpoint_faults_total`). (label `direction` (`received` or `sent`); always present.) |
| `elk_endpoint_faults_total{kind="drop"}` | counter | Reply frames an endpoint fault acted on, by kind. A endpoint fault is set from code (@ref elk_set_fault "elk_set_fault()"), not on a device; this counts the replies it delayed, dropped, replaced by a disconnect or corrupted, and the restarts of the endpoint. When several kinds fire for one reply only the one that took effect counts: `restart` wins over `disconnect`, `disconnect` over `drop`, and `drop` over `delay` and `corrupt`. The reply still counts in `elk_frames_total` as sent (the endpoint fault acts after the frame hook); `elk_bytes_total` counts only what was written. The faults of devices are counted by `elk_device_faults_total`. (label `kind` (`delay`, `drop`, `disconnect`, `corrupt` or `restart`); always present, 0 until an [endpoint fault](../../library/library-endpoint-faults.md) fires.) |
| `elk_bytes_total{direction="received"}` | counter | Bytes moved on client connections, datagrams or the serial line, by direction. Counts the bytes the transport reads from and writes to the client connections, the UDP socket or the serial line. Under TLS it counts the plaintext, not the encrypted bytes on the wire. A datagram counts only when it was accepted (received) or the send succeeded (sent). The HTTP endpoint is not included. (label `direction` (`received` or `sent`); always present.) |
| `elk_response_latency_seconds_bucket{le="0.001"}` | histogram | Time from a request to its scheduled response. It mainly shows injected `delay` faults: the time is the scheduled delay, not the network round trip. Buckets run from 1 ms to 10 s (`le` 0.001, 0.005, 0.01, 0.025, 0.05, 0.1, 0.25, 0.5, 1, 2.5, 5, 10, +Inf), with the usual `_sum` and `_count` series. (always present.) |

## Connections

| Series | Type | Meaning |
|---|---|---|
| `elk_connections_active` | gauge | Open client connections. TCP modes only. The UDP and serial modes have no connections, so it stays at 0 there. (TCP modes.) |
| `elk_connections_total` | counter | Accepted client connections. TCP modes only. The UDP and serial modes have no connections, so it stays at 0 there. (TCP modes.) |

## Control API

| Series | Type | Meaning |
|---|---|---|
| `elk_control_requests_total{result="ok"}` | counter | Runtime control API requests, ok or error. `error` counts HTTP status 400 and up. The series is present only with `(http (control on))`. (label `result`; needs `(control on)`.) |

## Devices

| Series | Type | Meaning |
|---|---|---|
| `elk_device_info{unit="1",name="Meter"}` | gauge | Always 1, one series per device. The labels carry the unit id and the device name. (per device.) |
| `elk_device_requests_total{unit="1"}` | counter | Requests that reached the device. Requests for unknown units are not counted here; see `elk_requests_total`. (per device.) |
| `elk_device_responses_total{unit="1",result="ok"}` | counter | Requests that reached the device, by outcome. The outcomes are the same as in `elk_responses_total`: `ok`, `exception`, `none` and `dropped`. (per device; label `result`.) |
| `elk_device_exceptions_total{unit="1",code="2"}` | counter | Exception responses by exception code. Counts exceptions from the device and from an `error` fault alike. The `code` label is the exception code in decimal. (per device; label `code`.) |
| `elk_device_faults_total{unit="1",kind="delay"}` | counter | Injected faults that fired, by kind. Kinds are `delay`, `drop`, `error`, `corrupt`, `disconnect`, `restart` and `sensor-disconnect`. Configured kinds appear even at 0. (per device; label `kind`.) |
| `elk_device_comm_errors_total{unit="1"}` | counter | Bus communication errors the device counted. The same count as FC 08 sub-function [0x000C](../../modbus/fc08-diagnostics.md). It is a 16-bit counter, so it wraps after 65535. (per device.) |

## MQTT broker

| Series | Type | Meaning |
|---|---|---|
| `elk_mqtt_sessions` | gauge | Clients connected to an MQTT broker endpoint. The clients whose CONNECT was accepted and that are still connected. Only an endpoint with MQTT framing (a [broker](../../library/library-mqtt-serve.md)) has the `elk_mqtt_` series; it has no `elk_requests_total` or per-device series. (only on an endpoint with MQTT framing.) |
| `elk_mqtt_packets_total{type="publish",direction="received"}` | counter | MQTT control packets of a broker endpoint, by type and direction. `type` is `connect`, `connack`, `publish`, `puback`, `pubrec`, `pubrel`, `pubcomp`, `subscribe`, `suback`, `unsubscribe`, `unsuback`, `pingreq`, `pingresp` or `disconnect`; `direction` is `received` or `sent`. A packet counts when the broker has parsed it (received) or queued it (sent), after the [frame hook](../../library/library-lifetimes.md) saw it. (only on an endpoint with MQTT framing.) |
| `elk_mqtt_publishes_total{direction="received"}` | counter | PUBLISH packets of a broker endpoint, by direction. `received` counts what clients publish (writes to a point or a topic that is no point), `sent` the publishes built for subscribers, the retained ones after a SUBSCRIBE included. (only on an endpoint with MQTT framing.) |
| `elk_mqtt_writes_total{result="ok"}` | counter | What became of the PUBLISH packets that clients sent to a broker endpoint. `result` is `ok` (the point was written), `function` (the topic is a function, which was called), `not_writable` (the point's `access` is `read-only` or `private`, or it is in a read-only table), `machine` (a machine drives the point), `out_of_range`, `bad_payload` (not a value of the point's type), `unknown_topic` (no point has the topic: the message is relayed) or `vetoed` (the access hook of the device refused). MQTT 3.1.1 cannot refuse a publish, so every one is acknowledged at QoS 1 and 2 whatever its result; this counter is where a refusal shows. (only on an endpoint with MQTT framing.) |
| `elk_mqtt_suppressed_total{reason="publish"}` | counter | Packets of a broker endpoint that a device fault suppressed. `publish` counts the publishes that an `error`, `drop` or `sensor-disconnect` fault of the device suppressed; `acknowledgement` the PUBACK or PUBREC that an `error` or `drop` fault suppressed after the write was applied. Delays and corruption are not suppressions: see `elk_device_faults_total` for the faults of Modbus requests. (only on an endpoint with MQTT framing.) |
| `elk_mqtt_relayed_total{result="queued"}` | counter | Messages of clients at topics that are no point, one per subscriber. `queued` counts those waiting to be sent or sent, `dropped` those that did not fit the client's buffer. Only an endpoint with MQTT framing (a broker) has it. |
| `elk_mqtt_retained_messages` | gauge | Retained messages of topics that are no point, kept by a broker endpoint (at most 32). |
| `elk_mqtt_retained_dropped_total` | counter | Retained publishes of a new topic that found the store full. Only a broker endpoint has it. |

## Remotes

| Series | Type | Meaning |
|---|---|---|
| `elk_endpoint_state{endpoint="front",state="up"}` | gauge | The [state](../../explanation/supervision.md#the-four-states) each endpoint of the context is in, one line per state. Exactly one line per endpoint is 1, the others are 0, so `elk_endpoint_state{state="down"} == 1` alerts on an endpoint. The list covers all endpoints of the context, so the `/metrics` of one endpoint shows the others too. An endpoint. A change shorter than one step of the context can be missed. (per endpoint of the context and state (`starting`, `up`, `down`, `stopped`); present on the `/metrics` of every endpoint that has an HTTP endpoint.) |
| `elk_remote_state{remote="plc",state="up"}` | gauge | The [state](../../explanation/supervision.md#the-four-states) a remote is in, one line per state. Exactly one line per remote is 1, the others are 0, so `elk_remote_state{state="down"} == 1` alerts on a broken link. `starting` until the remote is asked something; `up` after a reply; `down` after a failed request. `elk_remote_up` is 1 only in `up`, and 0 in both `starting` and `down`. (per [remote](../../config/remote/index.md) and state (`starting`, `up`, `down`); absent when the context has none.) |
| `elk_remote_up{remote="plc"}` | gauge | 1 while the last request to a remote PLC got a reply, 0 otherwise. The same value as [`remote-ok?`](../../config/remote/remote-ok.md): 0 before the first request and after a. (per [remote](../../config/remote/index.md); absent when the context has none.) |
| `elk_remote_reply_age_seconds{remote="plc"}` | gauge | Seconds since a remote PLC last answered. The series is absent until the first reply. The same time as. (per [remote](../../config/remote/index.md) that has answered at least once.) |
| `elk_remote_requests_total{remote="plc",result="sent"}` | counter | Requests to a remote PLC, by outcome. `sent` counts requests that were started, `ok` those answered without an exception, `failed` those that. (per [remote](../../config/remote/index.md) and result: `sent`, `ok`, `failed`, `dropped`.) |
