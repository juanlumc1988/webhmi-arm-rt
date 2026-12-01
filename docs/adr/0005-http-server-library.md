# ADR-0005: HTTP server library: cpp-httplib, with a thread per WebSocket connection to plan for

- Status: accepted
- Date: 2026-12-01
- Decides: the server of the spike of E5 (milestone M4). Narrows D1 (licence): Mongoose cannot be
  in the product. Informs E4 (WebSocket) and E6 (security).

## Context

The web side serves the API, the front end and, from M5, a WebSocket with the telemetry, on a board
that is shared with a real-time process. The first adapter (E2.2) was cpp-httplib. The roadmap asked
for it to be compared with the alternatives before the telemetry was built on it (E5), with a table of
memory, size and latency per option, and the capability for WebSocket.

What was done, all of it in the repository:

* The same minimal application (`tools/server_bench`: `GET /ping`, `GET /status` of about 400 bytes,
  `POST /echo`) behind each adapter, one executable per adapter built from one source, and one with no
  server as the baseline to subtract. `scripts/bench-server.sh` measures them.
* A second adapter, **Mongoose** 7.24 (`-DWEBHMI_WITH_MONGOOSE=ON`, fetched and pinned, never vendored),
  and a contract of sixteen tests that **both adapters pass** (`tests/unit/test_http_server_contract.cpp`):
  the request as the application expects it, the response, the limits on bodies, the cap on connections,
  stopping, timeouts, keep-alive. The contract found a defect in the Mongoose adapter (it did not
  go on to the second request of a kept-alive connection), which is what it is for.
* What cpp-httplib does with WebSocket in the version pinned, as tests that fail if a newer one changes
  it (`tests/capability`), and what a connection costs on each library (`scripts/bench-ws.sh`).
* The harness for the real-time side (E7.1 to E7.3) and its dry run on a host
  ([`docs/benchmarks/host-dry-run.md`](../benchmarks/host-dry-run.md)).

Boost.Beast (E5.4) is optional in the roadmap and **was not evaluated**: with the two that were, the
decision does not depend on it (see Alternatives).

## Evidence

Measured on this machine (a virtual machine, 4 vCPUs, x86-64, kernel not `PREEMPT_RT`), RelWithDebInfo,
loopback, `wrk` against `/api/v1/status`-sized answers, the server on CPUs 0 and 1 and the load on 2 and 3.
The memory and latency are of an x86-64 VM and say what is different between the libraries, not what the
board will show (E7.4). The sizes are of ARM too.

**Size** of the executable, stripped, in KiB (the application and the server, dynamically linked to the
C and C++ libraries). Of it, what the library costs, over the baseline with no server:

| | x86-64 | armv7 | aarch64 | the library |
|---|---|---|---|---|
| no server (baseline) | 62 | 34 | 66 | |
| cpp-httplib 0.69.0 | 467 | 270 | 451 | +405, +236, +385 |
| Mongoose 7.24 | 246 | 138 | 258 | +184, +104, +192 |

**Memory and threads**, with two serving threads asked for (KiB):

| | baseline | cpp-httplib | Mongoose |
|---|---|---|---|
| resident, idle | 3,724 | 4,492 | 3,964 |
| threads, idle | 1 | 4 (main, listener, 2 serving) | 2 (main, the loop) |
| 32 idle keep-alive connections add | | 20, no thread | 16, no thread |
| peak resident under load (32 connections) | | 4,552 | 5,012 |

**Latency and throughput** under `wrk` at saturation (the connections ask again as soon as they are
answered), 10 s each. This is the worst load the server can be given, not the load of an HMI:

| connections | | cpp-httplib, 2 threads | cpp-httplib, 4 threads | Mongoose |
|---|---|---|---|---|
| 1 | requests/s | 23,219 | 23,279 | 27,670 |
| | p50 / p99 / max, us | 38 / 374 / 16,230 | 39 / 154 / 7,220 | 33 / 113 / 3,270 |
| 8 | requests/s | 46,190 | 67,109 | 81,352 |
| | p50 / p99 / max, us | 45 / 14,010 / 45,640 | 68 / 6,130 / 13,020 | 90 / 227 / 3,430 |
| 32 | requests/s | 47,340 | 65,050 | 101,301 |
| | p50 / p99 / max, us | 60 / 64,310 / 89,680 | 95 / 44,190 / 64,780 | 303 / 599 / 5,030 |

**WebSocket**: 64 bytes pushed ten times a second to each connection (a telemetry stream at 10 Hz),
with N clients (`webhmi-ws-load`). Threads and resident memory of the server, and its CPU as a share of
one CPU:

| N | cpp-httplib (no heartbeat) | cpp-httplib with the library's heartbeat | Mongoose |
|---|---|---|---|
| 1 | 4 threads, 4,404 KiB, 0.0% | 5 threads, 4,420 KiB, 0.1% | 2 threads, 3,928 KiB, 0.2% |
| 8 | 10 threads, 4,600 KiB, 0.5% | 18 threads, 4,716 KiB, 0.5% | 2 threads, 4,096 KiB, 0.2% |
| 16 | 18 threads, 4,880 KiB, 0.9% | 34 threads, 5,076 KiB, 1.0% | 2 threads, 4,392 KiB, 0.4% |
| 64 | 66 threads, 6,304 KiB, 2.9% | 130 threads, 7,044 KiB, 2.6% | 2 threads, 5,848 KiB, 0.9% |

About 31 KiB resident per connection on Mongoose and between 31 and 43 on cpp-httplib: the memory of a
connection is not what differs. What differs is the thread: **one per connection on cpp-httplib** (two
with its heartbeat), none on Mongoose. Each of those threads has a stack of 8 MiB of address space (the
daemon fixes it, `config::kThreadStackBytes`), which the memory limit of the process counts.

**Capability** of cpp-httplib with WebSocket (tests that run on every build): the handshake of RFC 6455,
text and binary messages, messages in fragments, close with status and reason in both directions, a limit
on the size of a message (close 1009), pings that end a peer that stopped answering, stopping the server
with connections open. A connection is served by a thread of the pool for as long as it lasts, so as many
connections as the pool has threads leave none for plain requests; the library's pool can grow beyond its
base up to a maximum, which keeps both. Mongoose does its WebSocket in the event loop, and what was tried
of it is what the probe does (the upgrade, the push to every connection, the clients that come and go);
its capabilities were not tested one by one as the other's were.

**Real-time side**: the dry run of the harness on a host gives no figure for the cost of the web side:
the host's own jitter (a worst cycle of 14 to 27 ms with the web side not running at all) is larger than
anything that could be attributed to it. The figure comes from E7.4, on the hardware.

## Decision

**The product's server is cpp-httplib**, behind `IHttpServer`, as it has been. Mongoose stays as an
opt-in adapter that is built and tested (the contract, in CI) and is not in the product.

The reasons, in order of weight:

1. **The licence.** Mongoose is GPL-2.0-only or commercial. A binary that links it can be distributed
   under the GPL, which this project is not (Apache-2.0, D1), or with a commercial licence from its
   authors. That is a purchase and a relation with a supplier that the project does not have, and it
   decides the question before the numbers do.
2. **The numbers do not ask for more.** At the loads of an HMI (a few requests a second, at most 16
   telemetry clients at 10 Hz, profiles that admit 4 to 64 connections) cpp-httplib is a server of 4.4
   MiB resident, 3% of one CPU at 64 WebSocket clients, and answers in tens of microseconds. What is
   better in Mongoose is real: half the binary (about 200 KiB less), twice the throughput, a 99th
   percentile of 0.2 ms against 14 ms with eight connections at saturation (connections wait for a free
   thread when there are more than threads), and no thread per WebSocket. They are advantages at
   saturation and in a count of threads, and the product has to prove it needs them first (E7.4), on the
   hardware, with the real-time side loaded.
3. **The choice stays open.** The contract of sixteen tests is passed by both adapters, and the
   application sees only `IHttpServer`. If the licence changes (a commercial licence, or a library that
   is as good with a licence that fits), changing is an adapter and not a rewrite.

## Consequences

For **E4 (WebSocket, M5)**, which is where this decision costs:

* `IWsServer` is shaped as **events** (a connection opened, a message, closed) with a **thread-safe,
  bounded send**, and not as the blocking loop of the cpp-httplib handler, so that an adapter that
  serves all its connections from one loop fits it. The cpp-httplib adapter runs the loop and turns it
  into the events; one thread of the telemetry pump writes to all the connections.
* The pool of cpp-httplib has the **base of `server.threads` for requests and grows up to that plus
  `telemetry.max_websockets` for the connections** (the library supports it, and it is tested). The
  application refuses an upgrade beyond `max_websockets` before it takes a thread. Without that, as many
  clients as threads starve the API.
* The library's **heartbeat is turned off** (it is a thread per connection) and the liveness of a client
  is judged by the pump, which pings from its own thread.
* **The limits that count threads count these**: the floor of `resources.memory_limit_bytes`,
  `(threads + 2) * 8 MiB + 8 MiB` today, becomes `(threads + max_websockets + 2) * 8 MiB + 8 MiB` unless
  the size of a thread's stack is lowered for everyone, which E4 decides with a measurement of the stack
  actually used (the library's router needs about 64 KiB for the longest path it accepts); and the
  `TasksMax=` of the units has to add `max_websockets`. A profile with 16 WebSocket connections has up
  to 16 more threads than one with none (the measured case is 18 threads against 4, because the base
  threads of the pool are used first), and twice that with the library's heartbeat.
* The connections of WebSocket count in `server.max_connections`: they are connections.

For the rest:

* Binary and memory, the library costs about 400 KiB of the image and 0.75 MiB of memory over a process
  that serves nothing. If the board is so tight that this is the problem, the answer is a different
  library, or a proxy in front, and the data to decide it is the one of the hardware.
* The tail of the latency of cpp-httplib at saturation (a 99th percentile of 14 ms with 8 connections on 2
  threads) is what a client that asks without pause gets when connections outnumber threads. The profiles
  bound it (4 to 64 connections, 1 to 4 threads), and the limits per client are E6.

To revisit if: the licence of the alternative changes; the telemetry needs more than about 32 clients, or
E7.4 shows the threads of the connections in the latency of the real-time side; or the hardware does not
have the RAM for the 4.4 MiB (it would have to be very small).

## Alternatives considered

**Mongoose.** Measured above, and better in every column of the table except the one that decides. It
stays as an adapter so that the decision can be reversed at the price of an adapter's build option.

**Boost.Beast.** Not evaluated (E5.4 is optional). It is permissively licensed (BSL-1.0) and
would be the third option if cpp-httplib's thread model were to block M5; it would need Boost and
Asio on the board's toolchain, which is a dependency of a different size from a header and a file, and a
measurement of its own. It is not needed for this decision, and the adapter interface and its contract
are what it would be built against.

**An event loop of our own over epoll.** A smaller server than either, and a surface of parsing and
state that the project would then have to own and fuzz (E6). It buys what Mongoose buys, and costs what
that library's authors have spent years on.
