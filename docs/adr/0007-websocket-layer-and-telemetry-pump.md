# ADR-0007: The WebSocket layer and the telemetry pump

- Status: accepted
- Date: 2026-12-01
- Decides: the design of E4 (milestone M5). Follows from [ADR-0005](0005-http-server-library.md)
  (the server library) and [ADR-0002](0002-rt-web-transport.md) (the telemetry ring).

## Context

M5 pushes the RT side's telemetry to browsers: N WebSocket clients get rate-limited telemetry, and a
slow client affects neither the others nor the RT side. What is fixed already:

* The telemetry is a single-producer, single-consumer ring in shared memory (ADR-0002). The web side is
  its **one** consumer: two readers of the ring would each see half of the events. The RT side never
  waits for it: a full ring drops the newest event and counts it.
* The server is cpp-httplib behind `IHttpServer` (ADR-0005). That ADR asked for an event-shaped
  `IWsServer` with a bounded, thread-safe send; a pool with a base of `server.threads` that grows by
  `telemetry.max_websockets`; the library's heartbeat off; and the thread-counting limits to count the
  new threads.
* `telemetry.rate_hz` and `telemetry.max_websockets` are validated by the configuration and not yet
  consumed by anything.

What the pinned version of the library (0.69.0) offers a server-side WebSocket handler, read from its
header and exercised by `tests/capability`: the handler runs on a thread of the pool for as long as the
connection lasts; `read()` can be bounded with `set_read_timeout()`, after which it returns `Timeout`
and the next call goes on where it was; `send()` is guarded by a mutex, so it may be called from another
thread, and it blocks for up to the server's write timeout when the peer is not reading; there is **no
public ping**, only the library's own heartbeat, which is a thread per connection; a limit on the size of
the messages it accepts exists (`set_websocket_max_message_length`), and an oversized one closes the
connection with 1009; and a stopped server ends the reads.

## Decision

### 1. The layer (E4.1): `IWsHandler` and `IWsConnection`, registered on the server

The application sees events and a connection handle, and no library type:

```cpp
class IWsConnection {            // thread-safe; shared with whoever keeps it
    uint64_t id() const;         // unique in the process's life, never reused
    std::string remote_address() const;
    bool open() const;
    WsSend send(std::string_view text);         // queues; never blocks
    WsSend send_latest(std::string_view text);  // replaces what is queued by an earlier send_latest
    void close(uint16_t code, std::string_view reason);
};
class IWsHandler {
    WsAdmission admit(const Request&);          // accept the upgrade, or the response to refuse it with
    void on_open(std::shared_ptr<IWsConnection>);
    void on_text(IWsConnection&, std::string_view);
    void on_close(IWsConnection&, uint16_t code, std::string_view reason);
};
// IHttpServer, before start():
bool set_websocket(std::string path, std::shared_ptr<IWsHandler>, std::string* error);
```

* **Per connection, calls are in order and not concurrent with each other**: `on_open`, then `on_text`
  for each message, then `on_close` exactly once, whatever ended the connection (the peer, a limit, an
  error, the server stopping). Different connections run concurrently. A handler must not block.
* `send` and `send_latest` **never block the caller**: a message goes into a bounded queue of the
  connection and is written by the connection's own thread. They return `kQueued`, `kReplaced` (a
  message that had not been written was replaced by the newer one: a client that does not keep up),
  `kFull` (the queue has no room: the message was not queued), `kTooLarge` or `kClosed`.
* Text only. A binary message from the client closes the connection with 1003.
* `admit` receives the upgrade request and answers with what the application's chain of middleware says
  (limits, authentication: [`daemon.h`](../../include/webhmi/daemon/daemon.h)), so that a WebSocket is
  refused exactly as the same request without the upgrade would be, and is where the cap of
  `max_websockets` is enforced (503, `Retry-After`).
* The adapter does what its library needs behind this. For cpp-httplib: the pool thread that serves
  the upgrade is the connection's thread and does **both** the reading and the writing, in one loop
  that reads with a short timeout (`ws_drain_interval_ms`, 10 ms by default) and writes the queue each
  time it comes round. **No thread is added per connection**, no write can block anyone but the
  connection it is for, and a message waits at most that interval. The ping/pong of the library is off.
  The pool is `ThreadPool(threads, threads + max_websockets)`, as ADR-0005 asked.
* The Mongoose adapter does **not** implement WebSocket in this milestone: it is the comparison build,
  not the product's server (ADR-0005), and `set_websocket` says so. Its place in the design is that
  the interface fits a single event loop (queue per connection, written when the socket is writable).
* `FakeHttpServer` gets WebSocket as well (a connection that is a queue in memory), so that the
  application is tested with no socket, and a contract suite holds the cpp-httplib adapter and the fake
  to the same behaviour.

### 2. The pump (E4.2): one thread that consumes the ring and one that is each connection's own

`telemetry::Pump` is a thread of its own, made by the daemon after the resources are applied, with an
absolute timer at the period of `telemetry.rate_hz`. Each tick it:

1. drains the ring, at most its capacity, through `IBridgeReader::drain_telemetry` (the reader owns the
   mapping, its re-attaching and the single consumer), the one consumer of the ring;
2. **coalesces by signal**: of the events of one signal in the tick, the latest value is kept, and the
   rest are counted (`coalesced`);
3. builds **one frame**, and gives it to the sink (the hub below), which `send_latest`s it to every
   connection. A tick with no news sends nothing: absence is the "paused stream" the front end has to
   cope with (E4.5), and a quiet system costs no frames.

The cost to the RT side is the one the ring already has: none. The pump reads with the consumer's
`try_pop`, never writes the producer's cache line, and never waits on anything the RT side holds.
`rate_hz = 0` or `max_websockets = 0` registers no endpoint and starts no pump.

### 3. Backpressure (E4.3): the latest wins, and a client that cannot take it is dropped

* The unit of telemetry is the **latest value**, so the policy for a client that does not keep up is to
  replace what it has not yet been sent (`send_latest`), not to queue: memory per client is bounded by
  one frame, whatever the client does, and the others are not slowed by it, because each connection's
  thread writes only its own.
* Each connection counts `frames_sent`, `frames_replaced` and its `queued_bytes`; the hub totals them
  and counts the connections refused (the cap) and ended for being slow. They are available to the
  application (and, later, to `/api/v1/status`).
* `telemetry.slow_client` chooses what happens to a client that has been unable to take a frame for
  `telemetry.slow_client_ms`: `"drop"` (the default) keeps replacing and counting; `"disconnect"`
  closes it with 1013 ("try again later"). A client that does not read at all is ended by the write
  timeout of the server anyway (the write fails, the connection closes, `on_close` fires).

### 4. The protocol (E4.4), version 1

JSON text messages, every one with `"v"` and `"type"`. Server to client: `telemetry`, `error`, `pong`.
Client to server: `ping`. A frame of `telemetry` carries the sequence of frames (`seq`), the time of the
latest event on the RT side's clock, the counters (`rt_dropped`, `coalesced`) and, for each signal that
changed, its latest `id`, `value`, `seq`, `ts_ns` and `flags`. An unknown `v` is answered with an `error`
that says which versions are supported, then 1008; a message that is not valid JSON, 1007; an unknown
`type` with an `error` and the connection stays; a message longer than `ws_max_message_bytes`, 1009. The
messages are schemas in [`docs/api/openapi.json`](../api/openapi.json) (the endpoint is
`GET /api/v1/telemetry` with an upgrade), checked by a contract test, and described in
[`docs/api/telemetry-websocket.md`](../api/telemetry-websocket.md). Adding a field is compatible;
changing one's meaning or removing it is a new `v`.

### 5. Liveness without a heartbeat thread

The library's heartbeat is a thread per connection, and its ping is not part of its public API. A dead
peer is found instead by: **TCP keepalive** on every accepted socket (`SO_KEEPALIVE`, with
`TCP_KEEPIDLE` 15 s, `TCP_KEEPINTVL` 5 s and `TCP_KEEPCNT` 3, so a peer that vanished is dropped within
about 30 s), by **the write timeout** (a peer that stopped reading), and by the application's own
`ping`/`pong` that a client may use. This replaces the pings of the pump that ADR-0005 expected.

### 6. What the limits count (the consequences ADR-0005 listed)

* The floor of `resources.memory_limit_bytes` is `(threads + max_websockets + 3) * 8 MiB + 8 MiB` (the
  `3` is the main thread, the listening thread and the pump), as it was `(threads + 2) * 8 MiB + 8 MiB`.
* The `TasksMax=` of the units leaves `threads + max_websockets + 3` and is held to it by the
  deployment test (`dedicated` 32, `shared` 16, `minimal` 8). `LimitNOFILE=` and `MemoryMax=` stay: a
  WebSocket is a connection of `server.max_connections` and costs about 40 KiB of resident memory
  (measured in ADR-0005).
* `server.max_connections` still counts every connection, WebSockets included, and
  `telemetry.max_websockets` is still validated not to exceed it.

## Consequences

* The thread of a connection does the reading and the writing: a message reaches the wire up to
  `ws_drain_interval_ms` after it was queued (10 ms by default), a latency that is small against the
  period of the telemetry (20 ms at 50 Hz, 500 ms at the `minimal` profile's 2 Hz) and that costs one
  wake-up per interval per connection. The daemon sets the interval from the profile: half the period of
  the telemetry, between 5 and 100 ms.
* A client that opens the connection and never sends anything is normal (telemetry is one-way). A
  client that sends nothing and does not read is ended by the write timeout, and its thread is free
  again.
* The upgrade is served on a pool thread, as any request is, and waits in the queue if all the threads
  are busy: a pool full of idle keep-alive connections delays a new WebSocket as it delays a new request.
  The profiles bound it (4 to 64 connections); a limit per client is E6.
* Limits that stay open, in E6 and not here: authentication of the upgrade beyond what the chain does
  (the chain is the same), origin checks, a limit of connections per client address, and TLS. Without TLS
  the daemon stays on loopback (ADR-0006).
* Subscriptions (a client asking for some signals only) are not in version 1. If they come, they are
  a new message type of the same version (an addition) or a new version.

To revisit if: the library's heartbeat or a public ping appears in a newer version (the keepalive may
then be complemented), the telemetry needs more than about 32 clients (a thread per connection is the
cost, ADR-0005), or E7.4 shows the threads of the connections in the latency of the real-time side.

## Alternatives considered

**Pump pushes with a blocking `send` to each client, from its own thread.** The simplest, and one client
that does not read stops the telemetry of all, for the write timeout each time. Rejected: it is the
case the milestone is about.

**A writer thread per connection (two threads each).** Isolation as good as the chosen one, at twice
the threads, twice the stacks of address space in the memory floor and in `TasksMax=`, for latency that
the 10 ms interval already gives.

**A fixed pool of writer threads shared by the connections.** A slow client still holds a writer for the
write timeout, so some clients starve if several are slow. Rejected for the same reason as the first.

**Each connection reads the ring.** The ring has one consumer. Rejected on correctness.

**A queue per connection of every telemetry event, not the latest.** Memory per client grows with how
slow the client is, and what a dashboard wants after a stall is the present, not the history. History is
a different feature (it would be read from a store, not pushed).
