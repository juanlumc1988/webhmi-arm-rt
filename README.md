# webhmi-arm-rt
Embedded web HMI for ARM Linux devices, served by a lightweight C++ server that coexists with real-time workloads. Configurable resource profiles, lock-free RT↔web bridge, PREEMPT_RT-aware, with unit tests and ARM cross-compilation.

**Status: 1.0.0, made without a board.** The web side runs end to end against a simulated real-time process: a
browser shows the real-time side's status and telemetry, and an operator that has signed in sends
it commands, all through a C++ daemon that reads and writes it through shared memory. There is no target hardware, and `1.0.0` was made without
one: the property it is named for (the web side not disturbing a real-time deadline) is **designed
for and not measured on any board**, and no release claims it as measured. What was tested, what was not,
and the procedure for whoever has a board, are in [`docs/hardware-validation.md`](docs/hardware-validation.md)
([ADR-0006](docs/adr/0006-scope-without-target-hardware.md)).

- [`docs/initial-scope.md`](docs/initial-scope.md): original context and scope (architecture, resource profiles, RT-coexistence requirements, test strategy).
- [`CHANGELOG.md`](CHANGELOG.md) and [`docs/release-limits.md`](docs/release-limits.md): what a release holds, and what it was and was not tested on.
- [`docs/roadmap.md`](docs/roadmap.md): epics, milestones, open decisions, and how work is split into pull requests and milestone branches.
- [`docs/adr/`](docs/adr/): the decisions that shape the code, and why.

## What exists

- **The bridge** (`include/webhmi/bridge/`, C++11): the data contract and a
  versioned shared-memory region; a wait-free SPSC ring for events, a seqlock
  and a triple buffer for latest-value data; and a command channel that
  validates on both sides. See [docs/adr/0002](docs/adr/0002-rt-web-transport.md)
  for why shared memory and not a socket.
- **`webhmi-rt-sim`** (`tools/rt_sim/`): stands in for the real-time process,
  following the same rules (fixed work per cycle, no allocation, bounded
  command intake) and reporting what its own calls into the bridge cost.
  `webhmi-rt-sim --help`.
- **`webhmid`** (`src/daemon/`): the web side. It reads the real-time process
  through the bridge and serves the API and the front end over HTTP
  (cpp-httplib behind our own `IHttpServer`, with our own router and middleware
  chain). It starts whether or not the real-time process is running, shows which,
  and follows it when it goes away and comes back. Loopback by default, with no login
  there and one (`auth.mode: "password"`) for anything else, stops cleanly on `SIGTERM`. `webhmid --help`.
- **The API** (`/api/v1/health`, `/version`, `/status`, `/commands`, and `/auth/*`), described by
  [`docs/api/openapi.json`](docs/api/openapi.json). A test holds the server to
  that document from both sides: every response it can give validates against
  it, and nothing is served that it does not describe.
- **The telemetry** (`/api/v1/telemetry`, a WebSocket): what the real-time side produces, pushed to up
  to `telemetry.max_websockets` clients at most `telemetry.rate_hz` times a second, the latest value of
  each signal. A pump that is the one consumer of the shared-memory ring, a layer of WebSocket that
  never lets a sender wait for a client (so a client that does not read costs one frame of memory and
  nobody else's time), and a protocol with a version, described by
  [`docs/api/telemetry-websocket.md`](docs/api/telemetry-websocket.md) and held to by the tests. The
  design is [ADR-0007](docs/adr/0007-websocket-layer-and-telemetry-pump.md).
- **Who may ask, and what they may do** ([ADR-0008](docs/adr/0008-authentication-sessions-and-commands.md)):
  a login with the roles `viewer` (reads) and `operator` (also sends commands), the passwords hashed
  with PBKDF2-HMAC-SHA256 (own code, checked against published vectors on every architecture; the
  file is made with `webhmi-passwd`), sessions in an `HttpOnly`, `SameSite=Strict` cookie that end
  by idleness and by age, and a lock on a client that fails again and again. What a browser can be
  made to do is refused (`Host` and `Origin` checks, `Content-Type`, no CORS, a `Content-Security-Policy`
  with no inline script), and the WebSocket is bound to its session. A request that changes anything,
  and every refusal, is written to an **audit** (`audit.path`: one JSON line each, a bounded queue and a
  writer thread, so that a slow disk costs lines and never a request or the real-time side). The
  daemon speaks plain HTTP: **for anything but the loopback put a proxy that ends TLS in front of it**
  ([`deploy/README.md`](deploy/README.md)); the configuration refuses an open listener with no login.
  The units are hardened (`scripts/verify-units.sh` scores them), and the parsers and the whole
  middleware chain are fuzzed (`tests/fuzz/`, with a corpus that replays as a test in every build).
- **The commands** (`POST /api/v1/commands`): `nop`, `set_mode` and `reset_counters`, for an `operator`,
  into the command channel of the bridge. A command is **not** queued for a real-time side that is
  not running or not publishing (503), a full queue is a 503 with `Retry-After`, and what the real-time
  side did with it is in the counters of `/status`; each one is in the audit with who sent it.
- **The front end** (`web/`: Preact, Vite and TypeScript, within a budget of 50 KB
  gzip, today 16 KB): status, telemetry, control and system views and a login, built into static files that
  `webhmid` serves precompressed. Node is for building and testing it and is never
  on the device. See [`web/README.md`](web/README.md), which also describes the
  mock of the API for developing without the device, and
  [docs/adr/0003](docs/adr/0003-front-end-framework-and-size-budget.md) and
  [0004](docs/adr/0004-front-end-delivery.md).
- **The configuration** (`include/webhmi/config/`): a strictly read JSON file laid
  over one of three resource profiles (`dedicated`, `shared`, `minimal`), with
  its problems reported together (those of reading first, then those of range and of
  settings that contradict each other) and a JSON Schema for editors. See
  [`docs/config/`](docs/config/README.md). `webhmid --config FILE --profile NAME`
  reads it, and the CPUs, priority and limits it names are applied to the process before it
  serves (`include/webhmi/platform/`).
- **The deployment** (`deploy/`): a systemd unit for each profile, with the limits of the profile
  asked of the service manager as well, the configuration file they share, and the kernel and cgroup
  settings that keep the web side off the real-time CPUs. See [`deploy/`](deploy/README.md).
- **`webhmi-bench-transport`** (`tools/bench_transport/`): the measurement behind
  ADR-0002.
- **The server comparison** (`tools/server_bench/`, `scripts/bench-server.sh`, `scripts/bench-ws.sh`):
  the same minimal application behind each `IHttpServer` adapter, and what a WebSocket connection
  costs on each library; the figures and the decision are in
  [ADR-0005](docs/adr/0005-http-server-library.md). The Mongoose adapter is opt-in
  (`-DWEBHMI_WITH_MONGOOSE=ON`, GPL-2.0-only or commercial) and is never part of the product.
- **The RT validation harness** (`tests/rt/`, `tools/rt_eval/`, `tools/ws_load/`): the scripts that
  measure the latency of a real-time thread with the web side not there and with it loaded
  (`cyclictest`, `wrk`, WebSocket clients, `stress-ng`), and the evaluator that decides whether the
  deadline was kept. Its dry run on a host, which validates nothing about the product, is in
  [`docs/benchmarks/`](docs/benchmarks/host-dry-run.md); the real run is E7.4, on the hardware: an open validation for whoever has a board, not a gate of the project.

## Installing

A release has a `.tar.gz` and a `.deb` for armv7 and for aarch64, and a `SHA256SUMS`: the daemon,
`webhmi-passwd`, the three systemd units, the front end, an example configuration, and the documents and
licences. [`deploy/README.md`](deploy/README.md) says where each file goes and what to do next; nothing
is started by installing it. From source, `DESTDIR=/path/to/rootfs cmake --install build --prefix /usr` puts
the same files there. Read [`docs/release-limits.md`](docs/release-limits.md) first.

**Versions** ([ADR-0009](docs/adr/0009-versions-freeze-packages-and-release.md)): the product has one
version, and each of its four interfaces (the HTTP API, the WebSocket protocol, the configuration
schema and the bridge contract) has its own, in its own document, by the rules of semantic versioning.
[`docs/interfaces.lock.json`](docs/interfaces.lock.json) holds what each was in each release, and a test
fails when a document changes and its version does not.

## Trying it

```console
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo
$ cmake --build build -j
$ (cd web && npm ci && npm run package)
$ build/webhmi-rt-sim --name /webhmi --duration-ms 600000 --quiet &
$ build/webhmid --static-dir web/dist
webhmid: listening on 127.0.0.1:8080
```

Then open <http://127.0.0.1:8080>. Stop the simulator and the page says the status is no
longer updating; start it again and the page follows it. `curl 127.0.0.1:8080/api/v1/status`
shows what the page shows.

## Building

Needs CMake 3.20 or newer, a C++17 compiler and git. The first configure
downloads GoogleTest, cpp-httplib and nlohmann/json (each pinned by tag and
commit and checked against it), so it needs network access; see
`cmake/WebhmiDependencies.cmake` for offline builds. The front end needs Node 22
and is built separately, in `web/`; the C++ build does not need it.

```console
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DWEBHMI_WERROR=ON
$ cmake --build build -j
$ ctest --test-dir build --output-on-failure
```

`-DWEBHMI_BUILD_SERVER=OFF` leaves out the HTTP server and the daemon, and with them
cpp-httplib, and builds the bridge, the simulator, the configuration and their tests: for working
on the real-time side. (The front end needs Node only if you build it.)

### Cross-compiling for ARM

On a Debian/Ubuntu host, with `g++-arm-linux-gnueabihf` (32-bit, the primary
target), `g++-aarch64-linux-gnu` and `qemu-user` installed:

```console
$ cmake -S . -B build-armv7 -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/arm-linux-gnueabihf.cmake
$ cmake --build build-armv7 -j
$ ctest --test-dir build-armv7 --output-on-failure   # runs under qemu-arm
```

`cmake/toolchains/aarch64-linux-gnu.cmake` does the same for 64-bit ARM. The
emulator is picked up automatically when `qemu-arm` / `qemu-aarch64` is on the
`PATH`; pass your own `-DCMAKE_CROSSCOMPILING_EMULATOR="qemu-arm;-L;<sysroot>;-cpu;cortex-a9"`
to emulate a specific core. Without an emulator the tests are built but `ctest`
fails, on purpose. QEMU user-mode emulation checks that the code builds and
runs on ARM; it does not reproduce real memory reordering or timing, so it does
not replace testing on the target.

## Testing the whole path

`ctest` runs the unit tests and starts `webhmid` and the simulator as processes of their
own. The check that a real browser shows the real-time side, signs in, sends a command that
the simulator carries out and is refused what a viewer may not do, on the host and under QEMU
with the ARM builds, is `web/e2e/smoke.mjs` (see [`web/README.md`](web/README.md)); CI
runs it for the host, armv7 and aarch64. The fuzz targets are built and run by
`scripts/fuzz.sh` (Clang), and their corpus is replayed by `ctest` everywhere.

## Static checks

`scripts/lint.sh` runs clang-format, clang-tidy and cppcheck over the C++
sources, and CI runs the same script. The front end is checked by `npm run verify`
in `web/` (strict TypeScript, tests, the build and the size budget), and the systemd units by
`scripts/verify-units.sh` (`systemd-analyze verify`, failing on any warning). `scripts/lint.sh --fix` applies
clang-format in place first. Needs `clang`, `clang-format`, `clang-tidy`,
`cppcheck` and `ninja`; CI uses the versions of Ubuntu 24.04 (LLVM 18,
cppcheck 2.13), and other versions can report different findings. The checks
are blocking: `.clang-tidy` treats every warning as an error.

## Limits of what is built

Written here so that nobody has to find them out. The details and the procedure to close each one are in
[`docs/hardware-validation.md`](docs/hardware-validation.md) and in the ADRs.

- **No board.** This release was not run on a board: the code is built for armv7 and aarch64 and its tests
  run under QEMU user-mode, which proves it compiles and behaves, and nothing about timing. The
  real-time coexistence is designed for and not measured.
- **No TLS in the daemon.** It listens on the loopback by default; across a network it goes behind a proxy
  that ends TLS ([`deploy/README.md`](deploy/README.md)), and then `server.trust_forwarded_for` and
  `server.allowed_hosts` say how to read the proxy. The daemon sends no `Strict-Transport-Security`.
- **Accounts are simple on purpose:** two roles, no multi-factor, no lock per user (a client address is
  what is throttled), no way to change a password from the page (`webhmi-passwd`, then a restart), and
  the sessions are in memory, so a restart ends them. The iterations of the password hash are 600 000 by
  default and were not timed on a board: calibrate them there (`webhmi-passwd --calibrate MS`).
- **The systemd units were verified, not started**: `systemd-analyze verify` and a score of their
  exposure run in CI; no real `systemd` booted them.
- **The packages were not installed on a board**, are not signed (checksums only), and are built with GCC 13
  against glibc 2.39: they need `libc6 >= 2.38` and `libstdc++6 >= 13.1` (an older image builds from source).
- **Fuzzing covers our parsers and chain**, not the HTTP parser and WebSocket framing of cpp-httplib,
  which are a third party's.

## License

Apache-2.0. See [LICENSE](LICENSE). What is fetched or bundled that is not ours, its licence and whether it
is in the packages: [`licenses/`](licenses/).
