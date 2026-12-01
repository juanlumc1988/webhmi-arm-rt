<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# The telemetry WebSocket, version 1

`GET /api/v1/telemetry`, upgraded to a WebSocket (RFC 6455), is how a page gets what the
real-time side produces without asking for it. The design is in
[ADR-0007](../adr/0007-websocket-layer-and-telemetry-pump.md); the messages are described, for the tests
to hold the server to them, in [`telemetry-websocket.json`](telemetry-websocket.json).

The endpoint exists when both `telemetry.rate_hz` and `telemetry.max_websockets` are above 0
([`docs/config`](../config/README.md)); otherwise the path is answered like any path that is not
there (404).

## Connecting

An ordinary upgrade request, which goes through the same middleware as every other request
(limits, authentication), so it is refused as that request would be: **401** or **403** from the
authenticator, **503** with `Retry-After: 1` when `telemetry.max_websockets` connections are open already,
**404** if the path is another. No sub-protocol is negotiated, and no `Origin` check is made
yet (E6).

In a browser:

```js
const ws = new WebSocket(`ws://${location.host}/api/v1/telemetry`);
ws.onmessage = (event) => { const message = JSON.parse(event.data); /* ... */ };
```

## Messages

Text frames only (a binary one ends the connection with 1003), each one a JSON object with `"v"`, the
version of the protocol, and `"type"`. A client **ignores the fields it does not know**: adding a field to
a message keeps version 1; changing the meaning of one, or removing it, is a new version.

### Server to client

**`telemetry`**: sent each interval of `1/rate_hz` s in which the RT side produced anything, and not in
one in which it did not.

```json
{"v":1,"type":"telemetry","seq":12,"ts_ns":98750,"rt_dropped":0,"coalesced":3,
 "signals":[{"id":1,"value":-5,"seq":40,"ts_ns":98700,"flags":0},
            {"id":2,"value":7,"seq":41,"ts_ns":98750,"flags":4}]}
```

| Field | Meaning |
|---|---|
| `seq` | Counts the messages the server built, from 1. A jump between two a client received is messages it did not (see below). |
| `ts_ns` | The time of the latest event in it, on the RT side's monotonic clock: not the wall clock. |
| `rt_dropped` | Events the RT side could not queue because its ring was full, in all, since it started (wraps at 2^32). Not a count of this client's losses. |
| `coalesced` | Events this message stands for beyond one for each signal: those that a later event of the same signal replaced in the interval. |
| `signals[]` | The latest event of each signal that had one in the interval, in order of `id`: `value` (raw: its meaning and scale are the application's, per `id`), `seq` (the RT side's count of events produced, the dropped ones included), `ts_ns`, `flags`. |

Numbers are exact integers, up to 2^64-1. A client that reads JSON numbers as IEEE doubles (every
`JSON.parse`) loses exactness above 2^53 in `value` and in `ts_ns`: the nanoseconds of the RT side's clock
pass 2^53 after about 104 days of uptime, and a raw value may be wider than 53 bits. A page that works with
differences of `ts_ns` (what it needs to draw a trace) is not affected by the first; one that needs
the second exactly uses a parser that keeps integers.

**`pong`**: the answer to a `ping`, carrying its `id` if it had one.

**`error`**: a message of the client's that the server will not take.

| `code` | When | The connection |
|---|---|---|
| `bad_json` | the text is not JSON | closed, 1007 |
| `bad_message` | JSON, but not a message of this protocol (not an object, no `v` or `type` of the right kind, a bad `id`) | closed, 1008 |
| `unsupported_version` | `v` is not one this server speaks; the message carries `"supported":[1]` | closed, 1008 |
| `unknown_type` | a message of version 1 with a `type` the server does not know | stays open |

### Client to server

**`ping`**: `{"v":1,"type":"ping","id":"a1"}`, with an optional `id` (an integer, or a string of at most
64 characters). It is how a page measures the round trip and tells a stalled connection from a paused
stream. A message is at most 4096 bytes: a longer one ends the connection (1009).

## What the client can count on

* **The present, not the history.** A client that keeps up gets every message. One that cannot take them
  has the latest held for it, one only, and the ones in between are replaced, never queued; it sees the
  jump in `seq`. What a dashboard wants after a stall is the present.
* **A slow client costs nobody anything.** Each connection is written by its own thread, so a client that
  stops reading stops only itself. If `telemetry.slow_client` is `disconnect` and it goes
  `telemetry.slow_client_ms` without taking a frame, its connection is closed with **1013**
  ("try again later"); with `drop` it is kept and counted.
* **A paused stream is silence.** When the RT side stops, or produces nothing, no message is sent. A
  client that wants to know the connection is alive sends a `ping`; the status of the RT side is
  `GET /api/v1/status`, not this.
* **A peer that vanished is found by the kernel** (TCP keepalive: about 30 s) and by the write timeout.

## What a client should do

Reconnect when the connection ends, **with a growing delay** (a second, doubling to thirty, with some
randomness) so that a restarted server is not met by every page at once, and on a close of **1013** or a
`503` wait the full delay before trying. Treat a long silence as a paused stream, not as an error. Treat
`seq` jumping as "I missed some" and `rt_dropped` growing as "the RT side lost some", which are different.

## Limits that are not here yet

Per-client rate limits, an `Origin` check, and TLS are E6. Without TLS the daemon listens on loopback by
default, and what is reached from a network is reached through a proxy that terminates it
([ADR-0006](../adr/0006-scope-without-target-hardware.md)).
