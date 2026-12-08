<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# What this release was and was not tested on

This release was built and tested on x86-64 and, under `qemu-user`, on armv7 and aarch64.
**It was not run on a board.** The property the project is named for, that the web side does not make a real-time deadline be missed,
is designed for and has a harness and a procedure, and **is not measured**: no figure of latency, jitter, memory
or throughput in this release is a figure of a board, and it does not claim real-time coexistence
([ADR-0006](adr/0006-scope-without-target-hardware.md)).

**What was tested**, on every commit of the release: GCC and Clang, Debug and RelWithDebInfo; AddressSanitizer
with UBSan, and ThreadSanitizer; the build without the server; armv7 and aarch64 under `qemu-user`, the unit
tests and the end-to-end check with a real browser; the parsers and the whole middleware chain fuzzed; the
systemd units checked with `systemd-analyze verify` and scored with `systemd-analyze security`; and the packages,
unpacked into a root file system and run from there (`webhmid --version`, `--print-config`), compared with the
list of what they may contain.

**What was not**, and what each limit means:

- **Real-time coexistence.** Nothing here shows that a real-time thread keeps its deadline with the web side
  running, on any SoC, kernel or load. `qemu-user` says that the code builds and behaves, and nothing about
  timing or about the order in which a weakly ordered core makes writes visible. To close it, run the
  procedure of [`hardware-validation.md`](hardware-validation.md) on the board.
- **The units were verified, not started.** No real `systemd` booted them: the syscall filter was checked
  against the calls the daemon makes, and not by running it under the sandbox.
- **The packages were not installed on a board.** They are built with GCC 13 against glibc 2.39 and need
  `libc6 >= 2.38` and `libstdc++6 >= 13.1`; an older image builds from source. They are not signed: the
  checksums say that the files are the ones the release workflow made.
- **No TLS in the daemon.** Across a network it goes behind a proxy that ends TLS
  ([`deploy/README.md`](../deploy/README.md)); it sends no `Strict-Transport-Security`.
- **A login was not timed on a board.** The password hash is 600 000 iterations of PBKDF2 by default, which
  can take seconds on a small core while the thread of the server is held: calibrate it there
  (`webhmi-passwd --calibrate MS`).
- **A command was not sent to a real real-time process**, but to a simulator that follows the same rules.
- **The HTTP parser and the WebSocket framing of cpp-httplib** are a third party's and are not fuzzed here.
