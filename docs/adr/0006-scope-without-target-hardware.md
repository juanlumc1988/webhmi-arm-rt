# ADR-0006: Release 1.0.0 without a target board: what it claims and where the limits are written

- Status: accepted
- Date: 2026-12-01
- Decides: D6, D8 and D9 of [`docs/roadmap.md`](../roadmap.md) (closed, with the reasons below), and
  what M7, E7.4 and E9 are.

## Context

The roadmap assumed a board by M7: "all the project's value is demonstrated at M7 and depends on
hardware" (§8), and E7.4, D6, D8 and D9 were gated on it, with `1.0.0` tied to a run of hours on it.
**There is no board, and there may never be one.** A roadmap whose last milestone cannot be reached
is a roadmap that cannot be closed, and the project could end unfinished for a reason that is not
about the software.

What the work up to M4 needed no board for: the bridge, the server, the profiles, the units and the
harness are all tested on a host and under `qemu-user`. What a board would settle, and a host cannot,
is short, and [`hardware-validation.md`](../hardware-validation.md) lists each item with what covers
it meanwhile:

* that the web side does not make the real-time side miss its deadline, which is the property the
  project is named for, and which depends on the SoC, its memory system and a `PREEMPT_RT` kernel;
* that the lock-free structures of the bridge hold under the real memory ordering of the cores
  (`qemu-user` on an x86 host does not reproduce reordering, as §8 already said);
* the memory, CPU and latency of the server on the board's cores, and the cost of TLS there;
* that the units, the kernel command line and the cpuset partition of `deploy/` work on a real system.

A major version is a statement about the **stability of the interfaces** (semantic versioning), and
says nothing about where the software has been run: an embedded project can reach `1.0.0` without a
board if it says, as part of the release, what it was not tested on.

## Decision

1. **The project closes at `1.0.0` without a board.** The release states what it was and was not
   tested on, in the README, in the release notes and in `hardware-validation.md`. The roadmap has no
   milestone that waits for hardware.
2. **What `1.0.0` means**: the interfaces are versioned and frozen (the HTTP API `/api/v1` and its
   OpenAPI document, the WebSocket protocol, the configuration schema, the shared-memory contract of
   the bridge), the code builds and passes its tests on x86-64 and, under `qemu-user`, on armv7 and
   aarch64, with GCC and Clang, under ASan, UBSan and TSan, and installable artifacts exist for the two
   architectures. **It does not mean** that real-time coexistence has been measured, nor any latency,
   memory or throughput figure of a board. The design for it (no lock, allocation or I/O on the
   real-time side, resource profiles, isolation steps documented) is stated as a design, with the
   harness to check it.
3. **M7 becomes "Release 1.0.0"**: the packaging that a host can test (E9, reduced), the freeze of the
   interfaces, the limits written, the tag. It needs nothing that may never come.
4. **E7.4 leaves the milestones.** It is an **open validation**: whoever has a board runs the
   procedure in `hardware-validation.md`; the result is a document under `docs/benchmarks/` and, if it
   changes anything, a `1.x` release. It is not a gate, it is not blocked, and the project is closed
   without it.
5. **D6 closed**: no SoC is chosen. The project targets generic ARMv7 and AArch64 Linux; the primary
   toolchain is armv7 `arm-linux-gnueabihf` (the most restrictive case) and aarch64 the secondary.
   Board-specific choices are the integrator's.
6. **D8 closed: termination at a proxy.** The daemon listens on loopback by default and does no TLS.
   In-process TLS is out of scope of `1.0.0` and is listed as a limit: it needs CPU and RAM data from
   the hardware to be decided, and adds a dependency (OpenSSL or mbedTLS) to the image. E6.2 is
   reduced to documenting that setup and what the daemon needs for it.
7. **D9 closed: out of scope.** What is delivered is a tarball and a `.deb` per architecture and the
   `cmake --install` rules; a Yocto recipe or a Buildroot package is the integrator's, written against
   their layer, machine and kernel.

## Consequences

* The project is, at `1.0.0`, **a tested implementation, a ready harness and a written procedure**,
  not a validated product. The risk that the roadmap named as the main one (§8: the value is
  demonstrated at M7) is not mitigated by closing; it is **made visible**, and whoever puts it on a
  board has to run E7.4 before relying on the real-time property. The README says so at the top.
* Authentication without TLS is only as safe as where the daemon listens and what stands in front of
  it. M6 (E6.1, E6.2) must make "loopback by default, a proxy that terminates TLS for anything else"
  a **tested** behaviour and a documented deployment, and not a convention: a listener that is reachable
  from a network without TLS is a limit of the release that the documents state.
* Two things that look like substitutes for the board are not, and the documents say so: a run of the
  harness on a virtual machine (its own jitter is larger than any effect, see
  [`host-dry-run.md`](../benchmarks/host-dry-run.md)) and anything under `qemu-system`, whose timing is
  emulated and gives figures that look like evidence of nothing.
* Cheap steps that cover part of the gap and are not blocked (in `hardware-validation.md`): the units
  started under a real `systemd` in CI (E6.3, where the runner allows it); the concurrent tests of the
  bridge on a native aarch64 machine, if one turns up; the harness on a bare-metal x86 machine with a
  `PREEMPT_RT` kernel, for the relative delta only.

To revisit if: a board, a native aarch64 machine or an x86 machine with an RT kernel becomes
available (E7.4, or part of it, is then a run, and its result a document and a release); a CI runner
for arm64 becomes available for the repository's plan (check which plans have it); or a user of the
project needs TLS on the device (a new ADR, with their data).

## Alternatives considered

**Tie `1.0.0` to a run on hardware (the original roadmap).** It makes the completion of the whole
project depend on a thing that may never exist, and it confuses two things: the stability of an
interface and the validation of a platform. Rejected for that.

**Remove the harness, M7 and the procedure.** Honest about the situation, and it throws away the only
thing that makes the claim testable later. The cost of keeping them is a document and scripts that
already exist.

**Validate on a virtual machine or under `qemu-system` with an RT kernel.** It produces figures, and
the figures would be read as results. Latency under emulation or on a shared host measures the
emulator or the host (the dry run showed 14 to 27 ms of worst cycle with the web side not running).

**TLS on the device now.** A choice made without the one datum that decides it (the cost on the
board), with a dependency in the image. The proxy default can be replaced later without a change to
the application.

**A Yocto recipe now.** A recipe is written against a layer, a machine and a kernel; with none of the
three it is a guess.
