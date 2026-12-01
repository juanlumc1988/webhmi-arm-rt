# Roadmap: epic map, milestones and PR split

Status: **a plan, with its progress marked** (the table in [§4](#4-milestones-events)). Scope
and motivation are in [`initial-scope.md`](initial-scope.md) (an English translation of the
original context document, cited here as "§n"). This file says **in what order**, **what has
to be decided first**, and **how the work is cut into commits and pull requests**. Phases 0-7
of §11 of the original document are kept as the base, with the adjustments justified in
[§7](#7-adjustments-to-the-starting-document).

## 1. Rules for splitting into PRs

Taken from how `mirrortest` (`docs/plan.md`) and `bitwise-bus` work, adapted to
this project. A **work item** is one commit, and a **milestone** is one branch and one PR
to `main`.

- **One work item = one commit.** Items are the `E<epic>.<n>` rows in
  [§5](#5-per-epic-detail-and-work-items), and the subject carries the
  identifier, e.g. `[E1.2] bridge: SPSC ring buffer`. Roughly ≤ ~400 lines of
  own code (excluding generated, vendored and data files), one single reason to
  exist, **its tests in the same commit**, and it must build and pass its own
  tests so history stays bisectable.
- **One milestone = one branch = one PR to `main`.** The branch is made from `main`, its
  commits are the work items of the milestone, and the PR is opened when they are in and
  merged with a merge commit. Then the branch is deleted and the next milestone starts from
  `main`. See [Milestone branches and PRs](#milestone-branches-and-prs).
- **Interface before implementation** wherever there are two sides (RT/web,
  server/logic): the first item fixes the interface and a *fake*; the next
  implements it. That lets epics proceed in parallel without blocking each
  other.
- **Definition of done (every PR; items 1-4 also hold for each commit)**:
  1. `cmake --build` + `ctest` green with GCC **and** Clang, `-Werror`.
  2. Green with `-fsanitize=address,undefined`; concurrency epics (E1, E4) also
     with **TSan**.
  3. ARM cross build and `ctest` under `qemu-user` green (from E0.3).
  4. Tests for the happy path **and** for the edge cases listed for the item
     (saturation, out-of-range values, wraparound, malformed input).
  5. If a design decision changes: a new or updated ADR in `docs/adr/`.
- **RT-side rules** (mandatory review on any commit touching `bridge/`): no
  `malloc/new`, no mutex shared with the web process, no I/O, no blocking;
  any saturation is handled by dropping or rejecting (§4.2).
- **Determinism**: no `unordered_*` on any path that affects observable output
  (API JSON, audit logs, generated files).

## 2. Prior decisions (gates)

Things that are not code but **block** code. Each one is closed with a short
ADR. The "Proposal" column is a recommendation, not a decision already made.

| ID | Decision | Blocks | Proposal |
|---|---|---|---|
| D1 | Project licence | E5.3 | **Apache-2.0**, like `bitwise-bus`, `rewind-mcu`, `bridgefex` and `mirrortest` (already applied in this repo). Consequence: **Mongoose (GPLv2/commercial; check the current licence, as §5 asks) is not compatible** with distributing the binary under Apache-2.0 (GPLv2-only is incompatible with Apache-2.0; GPLv3 is compatible). It could only come in as an opt-in adapter, fetched at build time (never vendored), or under a commercial licence. **Checked in E5.3: Mongoose 7.24 is GPL-2.0-only or commercial, as feared; it is an opt-in adapter that is built and tested in CI and is not in the product ([ADR-0005](adr/0005-http-server-library.md)).** |
| D2 | C++ standard | E0.1 | **C++17** for the application, and `bridge/` (contract + SPSC + seqlock) written in **C++11**, so it builds with the oldest toolchain the BSP may ship or can be shared with an RT side written to another standard. Check the BSP's GCC version before fixing this. Reference: `rewind-mcu` pins C++98 for what goes to the MCU; `bitwise-bus` uses C++17 and tests its installed package with a C++11 consumer. |
| D3 | Test framework | E0.1 | **GoogleTest/gmock** (§10 of the document; gmock makes `IHttpServer` fakes easier), fetched with `FetchContent` pinned by tag + verified commit, as in `mirrortest/cmake/MtDependencies.cmake`. Alternative: vendored doctest (`rewind-mcu`, `bitwise-bus`), no network needed in CI. |
| D4 | Configuration format | (closed) | **Decided: JSON**, the most widely known and used format for web configuration, familiar to the intended audience as well as to the author. One format only: no TOML, no YAML (dropped from the list in §6 of the original document). Parsed with `nlohmann/json` (MIT, header-only, C++11), pinned by tag + verified commit. Standard JSON only, so no comments: the keys are documented in the docs, optionally with a JSON Schema as an editor aid, and an unknown key is an error. The API is JSON as well. |
| D5 | Front end | E8 | **Decided by [ADR-0003](adr/0003-front-end-framework-and-size-budget.md): Preact 10 + Vite + TypeScript, within a budget of 50 KB gzip for the initial load**, measured (the same page is 0.7 KB in vanilla, 6 KB in Preact, 46 KB in React) and checked by CI. Node only at build/CI time, never on the device (§2). |
| D6 | SoC / ARM32 vs ARM64 / RT kernel | E7.4, E0.2 | Pending hardware (§12). Meanwhile, primary toolchain **armv7 `arm-linux-gnueabihf`** (the most restrictive case) and aarch64 as secondary. **There is no board and none is expected ([ADR-0006](adr/0006-scope-without-target-hardware.md)): it stays pending and nothing else waits on it.** |
| D7 | RT↔web transport: shm+SPSC vs non-blocking UNIX socket | E1.6 | Shm+SPSC by default; the socket stays as an alternative if the rate is low, **decided after measuring** with the simulator (E1.5). |
| D8 | TLS on the device vs termination at a proxy | E6.2 | Decide with CPU/RAM data from the real hardware (§7.3, §8). **Default, with no hardware: termination at a proxy, the daemon listening on loopback only; in-process TLS deferred ([ADR-0006](adr/0006-scope-without-target-hardware.md)).** |
| D9 | BSP integration (Yocto / Buildroot) | E9 | Pending knowing what the target hardware uses. With no board, E9 is reduced to installation that a host can test ([ADR-0006](adr/0006-scope-without-target-hardware.md)). |

## 3. Epic map

| Epic | Content | Phase in §11 | Depends on | Risk |
|---|---|---|---|---|
| **E0** Foundations | CMake, toolchains, CI, linters, ADRs | 0 | D1-D3 | Low |
| **E1** RT↔web bridge | Data contract, SPSC, seqlock/triple buffer, shm, RT simulator | 1 | E0 | **High** (correctness under concurrency, weakly ordered ARM) |
| **E2** Server and minimal API | `IHttpServer`, adapter, endpoints, OpenAPI, binary | 2 | E0 (E1 via *fake*) | Medium |
| **E3** Configuration and profiles | Schema, profiles, resource application, systemd/cgroups | 3 | E0 (E2 to apply limits) | Medium |
| **E4** WebSocket and telemetry | WS layer, rate-limited pump with backpressure | 4 | E1, E2, E3, E5.1 | Medium |
| **E5** Server spike | Measurement harness, alternative adapters, ADR | 5 | E2 (E7 for RT latency) | Medium |
| **E6** Security | Auth, TLS, hardening, audit, fuzzing | 6 | E2, E3 | Medium |
| **E7** RT validation | cyclictest scripts, load, evaluator, results on hardware | 7 | E1.5 (E7.4 needs hardware) | **High** (depends on hardware) |
| **E8** Front end | Scaffold, API mock, views, packaging | (in 2) | E0, D5 | Low |
| **E9** BSP packaging | Installation (`cmake --install`, tarball or `.deb`) and versioning; Yocto/Buildroot recipe only once D9 is known | (not in the document) | D9, M3 | Low-medium |

### Dependency graph

```mermaid
flowchart LR
  D["Decisions D1-D3"] --> E0
  E0 --> E1
  E0 --> E2
  E0 --> E3
  E0 --> E8
  E1 -->|"RT simulator"| E7
  E1 --> E4
  E2 --> E3
  E2 --> E5
  E2 --> E4
  E3 --> E4
  E5 -->|"WS available?"| E4
  E2 --> E6
  E3 --> E6
  E4 --> E6
  E5 --> E7
  E6 --> E7
  E3 --> E9
  E7 --> E9
```

**Critical path:** `E0 → E1 → E2 → E5.1 → E4 → E6 → E7.4`. These can run in
parallel: E3.1-E3.2 and E8 (they only need E0), E1 and E2 (the server uses a
`FakeBridge` until E1 lands), and E7.1-E7.3 (the harness can be debugged on any
Linux host, although only E7.4 validates anything).

## 4. Milestones (events)

Each milestone has a verifiable "done when".

| Milestone | Name | Done when | Status |
|---|---|---|---|
| **M0** | Foundations | CI green: GCC and Clang on host, ASan+UBSan, TSan, armv7 build with `ctest` under `qemu-user`. | done (#2) |
| **M1** | Bridge proven | SPSC and snapshot pass concurrent stress under TSan with no reports; the RT simulator writes and a separate process reads over shm, with correct drop counters and a bounded, measured cost of `push` on the RT side; the command channel saturates by rejecting, never blocking. | done (#3) |
| **M2** | Hello HMI | A browser shows `/api/v1/status` with data from the RT simulator, and the response validates against OpenAPI; on host and under QEMU. | done (#4-#7) |
| **M3** | Applicable profiles | The three profiles load, validate and apply (affinity, `nice`, limits); systemd units verified with `systemd-analyze verify` in CI. | done (#9) |
| **M4** | Server decided | Accepted ADR with a RAM, binary size and latency table per option, including WebSocket capability, plus indicative RT-impact numbers from the harness dry run on a host (E7.3); the final numbers come at M7. | done (#10) |
| **M5** | Live telemetry | N WS clients receive rate-limited telemetry; a slow client affects neither the others nor the RT side. | next |
| **M6** | Secure | Auth, limits, hardening and (if D8 requires it) TLS; fuzzing of the request and configuration parsers with no open findings. | |
| **M7** | RT validated on hardware | For each profile: maximum RT latency with the web under load ≤ the defined deadline, and delta against the baseline ≤ the agreed threshold, over a run of hours (§7.4). **Gate: hardware.** | blocked: no board ([ADR-0006](adr/0006-scope-without-target-hardware.md)); procedure and what covers the gap in [`hardware-validation.md`](hardware-validation.md) |

Suggested releases: `0.1.0` after M2, `0.2.0` after M5, `1.0.0` only after M7. M7 waits for hardware, so every release until then is `0.x` and claims no real-time coexistence (what a release may and may not say is in [`hardware-validation.md`](hardware-validation.md)).

### Milestone branches and PRs

Two levels: a **milestone** (one branch, one PR) and its **commits** (one per work item).

- **Milestone branch**: `milestone/m<N>-<slug>`, made from `main` when work on the milestone
  starts (names in the table below). Keep it short-lived: merge `main` into it whenever
  `main` moves.
- **Milestone PR**: from `milestone/m<N>-<slug>` to `main`, titled `[M<N>] <name>`, with the
  description below. Open it when the "done when" criterion is met, and merge it once its CI
  is green, with a merge commit (not squash, not rebase), so `main` shows one merge per
  milestone and keeps the item commits. Then delete the branch (Settings > General >
  "Automatically delete head branches" does it) and start the next one from `main`.
- **Every epic is part of a milestone's branch**: where an epic spans two milestones (E3, E7)
  its items are in the two. There are no intermediate PRs, branches or "draft" states to keep.
- **Work outside any milestone** (E9, fixes, documentation) goes to `main` the same way: a
  short-lived branch, one PR, merged, deleted.
- CI runs on pull requests and on pushes to `main` (see E0.3), once per branch: a newer
  commit cancels the run of the one before it.

| Milestone | Branch | Work items |
|---|---|---|
| M0 | `milestone/m0-foundations` | E0.1-E0.5 |
| M1 | `milestone/m1-bridge-proven` | E1.1-E1.6 |
| M2 | `milestone/m2-hello-hmi` | E2.1-E2.7, E3.1-E3.2, E8.1-E8.4 |
| M3 | `milestone/m3-applicable-profiles` | E3.3-E3.5 |
| M4 | `milestone/m4-server-decided` | E5.1-E5.5, E7.1-E7.3 |
| M5 | `milestone/m5-live-telemetry` | E4.1-E4.5 |
| M6 | `milestone/m6-secure` | E6.1-E6.5 |
| M7 | `milestone/m7-rt-validated` | E7.4 |

That is 8 milestone PRs to reach M7. The 46 work items stay visible as commits. E7.1-E7.3
sit in M4 because the server ADR needs their indicative numbers; they only depend on E1.5.
E9 belongs to no milestone.

Milestone PR description:

```markdown
## Goal
One sentence: what this milestone makes true.

## Done when
- [ ] <criterion copied verbatim from the roadmap> - evidence: <CI run URL, measured numbers, demo>

## Contents
Work items: E<x>.<n> <title> (<commit>)

## Decisions and ADRs
Closed: D<n> (ADR-<nnnn>). Changed: <...>. "None" if none.

## Deviations from the roadmap
Items added, dropped or merged, scope moved, and why. "None" if none.

## Known limits and follow-ups
What is not covered, with issue links.

## Review focus
Where to look first: the parts that are easiest to get subtly wrong, the evidence for each
criterion, and the deviations.
```

## 5. Per-epic detail and work items

Items are listed in merge order within each epic, and each one is one commit.
"Edge cases" is the minimum that the tests of that item must cover.

### E0. Foundations (M0)

| Item | Content | Tests / edge cases |
|---|---|---|
| E0.1 | Root `CMakeLists.txt`, the directory layout of §9, a minimal `webhmi_core` library, option `WEBHMI_WERROR`, GoogleTest through a pinned and verified `FetchContent`. ADR-0001 (D2, D3). | A trivial test to prove the wiring; builds with GCC and Clang. |
| E0.2 | Toolchains `cmake/toolchains/arm-linux-gnueabihf.cmake` and `aarch64-linux-gnu.cmake` with `CMAKE_CROSSCOMPILING_EMULATOR` for `qemu-user`. Reuse the one from `bitwise-bus`. | `ctest` of the trivial test under QEMU. |
| E0.3 | CI on GitHub Actions: GCC/Clang × Debug/RelWithDebInfo matrix, an ASan+UBSan job, a TSan job, an armv7 cross job with `qemu-user`. Start from `bitwise-bus/.github/workflows/ci.yml` (`permissions: contents: read`, `concurrency`). Triggers: `pull_request` for any base branch, and `push` on `main` and `milestone/**`. | The jobs themselves. |
| E0.4 | `.clang-format`, `.clang-tidy`, `cppcheck`, a lint job (non-blocking at first, blocking once clean). | Lint clean on the existing code. |
| E0.5 | `docs/adr/` with a template; a Claude Code `SessionStart` hook (like `bridgefex/.claude/hooks/session-start.sh`) that installs `cmake`, `ninja`, `clang`, `g++-arm-linux-gnueabihf` and `qemu-user`, so cloud sessions can build and test on ARM. | The hook is idempotent and does nothing outside remote sessions. |

### E1. RT↔web bridge (M1)

The epic with the highest technical risk; see also the notes in [§7](#7-adjustments-to-the-starting-document).

| Item | Content | Tests / edge cases |
|---|---|---|
| E1.1 | **Data contract**: versioned header (magic, version, sizes), fixed-layout POD structs, `static_assert` on size, alignment and `is_always_lock_free` of the atomics used. | `sizeof`/`offsetof` pinned; wrong version/magic rejected; builds on armv7 and aarch64. |
| E1.2 | **SPSC ring buffer** over caller-provided memory (no shm yet). `try_push`/`try_pop`, power-of-two capacity, free-running counters with a mask, explicit drop with a loss counter, `acquire/release` atomics. | Empty/full, 32-bit wraparound, a push that does not fit leaves the state unchanged, randomised reference model, **concurrent producer/consumer test under TSan**. |
| E1.3 | **"Latest value" snapshot**: seqlock with RT as the only writer and web as the reader (access through *relaxed* atomic words plus fences, not a `memcpy` of non-atomic data). For the web→RT direction, a **triple buffer** (the RT reader never retries or waits). | A torn read is never observed (stress with self-verifying patterns); the writer never blocks; the seqlock reader retries with a cap. |
| E1.4 | **POSIX shared-memory region**: RAII wrapper over `shm_open`/`mmap`/`ftruncate`, create/attach/validate header, restrictive permissions. | Two processes (`fork`) exchange data; attaching to a region with the wrong version fails cleanly; cleanup on destruction. |
| E1.5 | **RT-side simulator**: process with a fixed period (absolute `clock_nanosleep`), optional `SCHED_FIFO`, writes telemetry and consumes commands. Measures and reports the worst-case `push` on the RT side. | Two-process integration; no `malloc` in the loop (checkable with a `malloc` hook in the test). |
| E1.6 | **Web→RT command channel**: reverse SPSC queue with validation and explicit saturation (reject, never block) and an audit *hook*. D7 is closed here with data. | Saturation; invalid commands never reach the RT side; order preserved. |

### E2. Server and minimal API (M2)

| Item | Content | Tests / edge cases |
|---|---|---|
| E2.1 | `IHttpServer`, `Request`/`Response`/`Handler` types, router and `FakeHttpServer` for tests. | Routes, disallowed methods, unknown route, malformed parameters. |
| E2.2 | **cpp-httplib** adapter (pinned and verified download), configurable thread pool, timeouts and a cap on body size. | Host integration with a real client; timeout; body too large. |
| E2.3 | `IBridgeReader` interface + `FakeBridge`; endpoints `/api/v1/health`, `/version`, `/status`. | State with and without data from the RT side; *stale* data flagged. |
| E2.4 | **OpenAPI 3** as the source of truth and a contract test that validates the real responses against the schema. | Every endpoint, including errors. |
| E2.5 | Serving the static front end (note: per §5, cpp-httplib's static-file methods are not thread-safe) with support for precompressed `.gz`. | MIME type, `ETag`/`If-None-Match`, path traversal. |
| E2.6 | **Middleware** chain (auth as a configurable no-op, limits, audit), so the server does not have to be reopened when E6 arrives. | Execution order, short-circuit. |
| E2.7 | `webhmid` binary: startup, signals (clean `SIGTERM`), wiring to the real shm from E1.4. | Start/stop; the web side still starts if the RT side is absent. |

### E3. Configuration and profiles (M2, M3)

| Item | Content | Tests / edge cases |
|---|---|---|
| E3.1 | Configuration model + JSON parsing (`nlohmann/json`, D4) + validation, with diagnostics instead of exceptions; optionally a JSON Schema that documents the file for editors (the C++ validation stays authoritative). Pure core, testable on host. | Missing fields, wrong types, ranges, unknown keys (an error, not ignored), comments and trailing commas rejected (strict JSON). |
| E3.2 | `dedicated`/`shared`/`minimal` profiles as **data** + merge and override. *Golden* tests. | Each profile loads and validates; partial override; nonexistent profile. |
| E3.3 | `IOsResources` platform layer (affinity, `nice`, policy/priority, `mlock`, `rlimit`) + fake + Linux implementation. | With the fake, the expected call sequence; in CI, real affinity on the runner. |
| E3.4 | Apply to the server the limits on connections, WebSockets, body, buffers and timeouts. Done for connections, body and timeouts, and `webhmid` applies the profile to its own process (files, memory, CPUs, policy, `nice`) before it serves; the limits on WebSockets and the telemetry rate are validated and wait for E4, which has the layer to apply them to, and no buffer is configurable yet. | Connection N+1 rejected; limits per profile. |
| E3.5 | `deploy/`: systemd units per profile (`CPUAffinity=`, `CPUQuota=`, `CPUWeight=`, `MemoryMax=`, `Nice=`, `TasksMax=`, `LimitNOFILE=`), kernel `cmdline` examples and cpuset partition examples (§7.2). | `systemd-analyze verify` in CI on every unit. |

### E4. WebSocket and telemetry (M5)

| Item | Content | Tests / edge cases |
|---|---|---|
| E4.1 | WebSocket layer (an `IWsServer` interface or an extension of `IHttpServer`) according to M4. | Handshake, ping/pong, close, fragmented messages. |
| E4.2 | **Telemetry pump**: consumes the SPSC and fans out to N clients at a limited, configurable rate; *coalescing* to the latest value. | Rate respected; N clients; the pump never blocks the RT side. |
| E4.3 | **Backpressure**: per-slow-client policy (drop oldest / disconnect) with observable counters. | A client that does not read; a client that drops mid-stream. |
| E4.4 | Versioned message protocol and JSON schema, with a contract test. | Unknown version; malformed messages. |
| E4.5 | Front end: live telemetry view (after E4.1), with light tests. | Reconnects after a dropped connection; copes with a paused stream. |

### E5. Server spike (M4)

| Item | Content |
|---|---|
| E5.1 | **Early check (before E4)**: does the chosen adapter support WebSocket in its current version? If not, that is a plan-blocking finding. Capability table. |
| E5.2 | Reusable measurement harness: the same minimal application behind `IHttpServer`, measuring RAM (RSS), binary size and request latency under `wrk`/`hey`. |
| E5.3 | Mongoose adapter, **opt-in and off by default**, fetched at build time and not vendored (D1). |
| E5.4 | (Optional) Boost.Beast adapter. Not done: the decision does not depend on it ([ADR-0005](adr/0005-http-server-library.md)). |
| E5.5 | Report + decision ADR; indicative RT-impact numbers come from the E7.3 dry run, the final ones from E7.4. Done in [ADR-0005](adr/0005-http-server-library.md): cpp-httplib stays; the RT-impact figure of the dry run is none, the host's jitter being larger than any effect ([`host-dry-run.md`](benchmarks/host-dry-run.md)). |

### E6. Security (M6)

| Item | Content | Tests / edge cases |
|---|---|---|
| E6.1 | Authentication: a suitable password hash and a session/token with expiry; CSRF, CORS and security headers. | Wrong password, expired token, constant-time comparison. |
| E6.2 | Termination at a proxy per D8, documented with what the daemon needs for it (it listens on loopback only). **In-process TLS (OpenSSL or mbedTLS) and certificate management are deferred**: they need CPU/RAM data from the hardware ([ADR-0006](adr/0006-scope-without-target-hardware.md)). | What the daemon owes the proxy is tested; a handshake test and expired/missing certificates only if TLS comes in. |
| E6.3 | systemd hardening: `NoNewPrivileges`, `ProtectSystem`, minimal `CAP_*`, no root. Where the CI runner allows it, the units are also started under a real `systemd` and their limits read back. | `systemd-analyze security` with a threshold. |
| E6.4 | Audit of commands sent to the RT side: **non-blocking** logging (it never holds a thread that serves the RT side) with rotation. | A full audit queue does not slow commands down. |
| E6.5 | Fuzzing (libFuzzer + ASan/UBSan) of the request, config and WS-message parsers. | Seed corpus under `tests/`. |

### E7. RT validation (M4, M7)

| Item | Content |
|---|---|
| E7.1 | `tests/rt/`: parametrised `cyclictest` scripts (duration, CPUs, deadline), CSV/JSON output and an **evaluator**, with unit tests, that decides pass/fail against a threshold (§7.4). |
| E7.2 | Load generator: `wrk`/`hey` + an own WebSocket client + a `stress-ng` profile. |
| E7.3 | Dry run of the harness on a Linux host with an RT kernel or a VM. It debugs the scripts; it **validates nothing** about the product. |
| E7.4 | Per-profile run on **real hardware** (hours), with results summarised in `docs/benchmarks/<hardware>.md` (raw data stays out of git, see `.gitignore`). **Gate: hardware (D6). Not scheduled: there is no board ([ADR-0006](adr/0006-scope-without-target-hardware.md)); the procedure for the day is in [`hardware-validation.md`](hardware-validation.md).** |

### E8. Front end

| Item | Content |
|---|---|
| E8.1 | ADR for the framework and the size budget (D5). |
| E8.2 | `web/` scaffold, reproducible build with a lockfile, an **API mock server** for development without the device, a CI job. |
| E8.3 | Status and configuration views, with light tests. |
| E8.4 | Precompression, and the decision to embed the front end in the binary or serve it from the filesystem. |

### E9. BSP packaging (proposed, not in the original document)

Reduced to what a host can test ([ADR-0006](adr/0006-scope-without-target-hardware.md)):
`cmake --install` rules, a tarball or `.deb` per architecture (armv7 and aarch64), versioning, and a
third-party licence inventory (relevant because of D1). A Yocto recipe or a Buildroot package, and the
size in the image, are detailed once D9 is known.

## 6. What to reuse from other repos

| Repo | What | How |
|---|---|---|
| all | Apache-2.0 `LICENSE` (byte-identical in the four) and the `.gitignore` template | Already applied. The rule of **not** having a bare `core` is kept (there is a `src/core/` here), and one is added so `*.service.d/` is not ignored. |
| `bitwise-bus` | `cmake/toolchains/arm-linux-gnueabihf.cmake`, `ci.yml` (matrix, sanitizers, `concurrency`), `package.yml` (armv7 + `qemu-user`), structure of `docs/roadmap.md` with "done when" | Base for E0.2 and E0.3. |
| `mirrortest` | `cmake/MtDependencies.cmake` (dependencies pinned by tag + verified commit, offline via `FETCHCONTENT_SOURCE_DIR_*`), `docs/plan.md` (rules and definition of done) | Base for E0.1 and for the rules in [§1](#1-rules-for-splitting-into-prs). |
| `bridgefex` | `.claude/hooks/session-start.sh` | Pattern for E0.5. The synergy in §4.3 (emitting JSON Schema/OpenAPI from headers) would be a new exporter in bridgefex; it is not on the critical path. |
| `rewind-mcu` | `core/include/rewind/ring_buffer.h` and `tests/test_ring_buffer.cpp` | **Do not port the ring buffer as is**: it synchronises with `volatile`, valid only for a single-core Cortex-M, and its own comment says SMP needs `acquire/release` atomics. What does carry over is the power-of-two capacity, free-running counters, all-or-nothing pushes and the randomised reference-model test. |

## 7. Adjustments to the starting document

Technical review of the original document. Apart from the translation to
English, it was not modified, except for the repository name in §13 (which also stopped being coherent once the name gained
`-rt`).

1. **Order: spike and WebSocket.** The spike (phase 5) comes after WebSocket
   (phase 4). If the chosen adapter did not support WebSocket, that would be
   found late. E5.1 is added as a check before E4. Verify against the current
   cpp-httplib version; nothing is assumed.
2. **Security spread out.** Leaving all security for phase 6 forces the server
   to be reopened. The middleware (E2.6) and the limits (E3.4) are moved
   earlier; E6 keeps what needs decisions (TLS, hash, sessions).
3. **Seqlock and TSan (§4.2, §10).** A seqlock over non-atomic data is a data
   race under the C++ memory model (undefined behaviour), and ThreadSanitizer
   does not model `atomic_thread_fence` well, so it will report false
   positives. It is designed with *relaxed* atomic words (E1.3). Also, the
   seqlock is only safe with **RT as the writer**: if RT were the reader it
   could retry without bound when the writer is preempted mid-write. For
   web→RT, a triple buffer.
4. **Atomics on ARM32.** `is_always_lock_free` must be guaranteed (in C++11 and
   14, `ATOMIC_*_LOCK_FREE == 2`). 64-bit atomics are lock-free on ARMv7-A but
   not on earlier cores, and may need `-latomic`. The contract's counters are
   32-bit unless justified (E1.1).
5. **Shared memory between processes.** Only lock-free atomics are valid. If a
   mutex between processes is ever needed: `PTHREAD_PROCESS_SHARED` +
   `PTHREAD_PRIO_INHERIT` + robust, and the RT side should not use it.
6. **Licences (§5, §12).** Apache-2.0 and Mongoose GPLv2 are not compatible for
   distributing the binary (D1); this narrows the open question in §12.
7. **Sources (§14).** The cpp-httplib link points at what looks like a fork
   (`omjego/cpp-httplib`) and the Mongoose link at what looks like a mirror
   (`git.nexlab.net`), not at the upstream repositories. Replace them when
   writing the spike ADR.
8. **PREEMPT_RT on ARM32 (§7.1).** The document already asks to verify it. As of
   today it may have changed since 6.12; check it against the BSP's actual
   kernel, not against generic documentation.
9. **Missing**: the front end as its own epic (E8), BSP packaging (E9),
   non-blocking logging, a third-party licence inventory and fuzzing (E6.5).

## 8. Main risks

| Risk | Mitigation |
|---|---|
| Bridge correctness on ARM (weak memory ordering) | Atomics with explicit semantics, TSan in CI, long stress on armv7 under QEMU (caveat: QEMU does not reproduce real reordering; it does not replace a test on the SoC). |
| All the project's value is demonstrated at M7 and depends on hardware | Harness ready and debugged earlier (E7.1-E7.3); an RT simulator that reproduces the rules of §4.2. **There is no board: the risk is not mitigated but made visible. M7 is blocked, no release claims real-time coexistence, and what covers each risk meanwhile, and what does not, is in [`hardware-validation.md`](hardware-validation.md) ([ADR-0006](adr/0006-scope-without-target-hardware.md)).** |
| Changing the HTTP server late | `IHttpServer` + `FakeHttpServer` from E2.1; WS check in E5.1. |
| Dependencies downloaded at build time (network) | Pinned by tag + verified commit, with an offline mirror as in `mirrortest`. |
