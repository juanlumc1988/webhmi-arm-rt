# ADR-0006: Scope without a target board: what is built, what waits, and what is claimed

- Status: accepted
- Date: 2026-12-01
- Decides: D8 (its default) and the scope of E6.2, E7.4 and E9 of [`docs/roadmap.md`](../roadmap.md).
  Leaves D6 and D9 pending, with nothing waiting on them.

## Context

The roadmap assumed that a board would exist by M7: "all the project's value is demonstrated at
M7 and depends on hardware" (§8), and E7.4, D6, D8 and D9 are gated on it. **There is no board, and
none is expected.** The work up to M4 did not need one: the bridge, the server, the profiles, the
units and the harness are all tested on a host and under `qemu-user`.

What a board would settle, and a host cannot, is a short list (the table of
[`hardware-validation.md`](../hardware-validation.md) has each item with what covers it meanwhile):

* that the web side does not make the real-time side miss its deadline, which is the property the
  project is named for, and which depends on the SoC, its memory system and a `PREEMPT_RT` kernel;
* that the lock-free structures of the bridge hold under the real memory-ordering of the cores
  (`qemu-user` on an x86 host does not reproduce reordering, as §8 already said);
* the memory, CPU and latency of the server on the board's cores, and the cost of TLS there;
* that the units, the kernel command line and the cpuset partition of `deploy/` work on a real
  system.

The rest of the roadmap (M5 WebSocket and telemetry, most of M6) does not depend on a board.

## Decision

1. **The work goes on without the board**, in the order of the roadmap: M5, then M6. Each result is
   claimed only as far as what covered it (the table of `hardware-validation.md`).
2. **No release claims real-time coexistence.** Versions are `0.x`; `1.0.0` stays tied to M7, as
   the roadmap had it. The README says that nothing has been measured on a board, and where the
   limits of what was checked are written.
3. **M7 and E7.4 stay in the roadmap, marked blocked** (not removed): the harness is built and
   dry-run (E7.1-E7.3), and `hardware-validation.md` has the procedure for the day there is a board,
   so that it is a run and not a project. No further work on them waits on this one.
4. **D8: termination at a proxy is the default**, the daemon listening on loopback only, as it does
   today. E6.2 is reduced to documenting that setup and what the daemon needs for it. **In-process
   TLS is deferred**: it needs CPU and RAM data from the hardware to be decided, and adds a
   dependency (OpenSSL or mbedTLS) to the image. It is an ADR of its own when there is data.
5. **E9 is reduced to installation** that can be tested on a host: `cmake --install` rules and a
   tarball or `.deb` per architecture (armv7 and aarch64). A Yocto recipe or a Buildroot package
   waits for D9, that is, for knowing what the target uses.
6. **D6 stays pending.** The primary toolchain stays armv7 `arm-linux-gnueabihf` (the most
   restrictive case) with aarch64 as secondary.

## Consequences

* The project is, until hardware exists, a **tested implementation and a ready harness**, not a
  validated product. The risk that the roadmap named as the main one (§8: the value is
  demonstrated at M7) is not mitigated by this decision, only made visible. The simulator and
  the harness lower the cost of the day, not the uncertainty.
* Two things that look like substitutes are not, and the documents say so: a run of the harness on a
  virtual machine (its own jitter is larger than any effect, see
  [`host-dry-run.md`](../benchmarks/host-dry-run.md)) and anything under `qemu-system`, whose timing is
  emulated and gives numbers that look like evidence of nothing.
* Cheap steps that do cover part of the gap, and that are not blocked: the units started under a
  real `systemd` in CI (E6.3, where the runner allows it); the stress suites of the bridge on any
  native aarch64 machine, if one turns up; the harness on a bare-metal x86 machine with a
  `PREEMPT_RT` kernel, for the relative delta only. Each is in `hardware-validation.md`, with what
  it would and would not show.

To revisit if: a board, a native aarch64 machine or an x86 machine with an RT kernel becomes
available (then M7 or part of it is a run); a CI runner for arm64 becomes available for the repository's
plan (check which plans have it); or the requirement of the real product turns out to need TLS on
the device.

## Alternatives considered

**Remove M7 and the harness from the roadmap.** Honest about the situation, and it throws away the
only thing that makes the claim testable later. The cost of keeping them is a paragraph and a
script that already exists.

**Validate on a virtual machine or under `qemu-system` with an RT kernel.** It produces figures, and
the figures would be read as results. Latency under emulation or on a shared host measures the
emulator or the host (the dry run showed 14 to 27 ms of worst cycle with the web side not running).

**TLS on the device now.** A choice made without the one datum that decides it (the cost on the
board), with a dependency in the image. The proxy default can be replaced later without a change to
the application.

**A Yocto recipe now.** A recipe is written against a layer, a machine and a kernel; with none of the
three it is a guess.
