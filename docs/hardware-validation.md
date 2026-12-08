<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# Validation status: what was tested without a board, and the limit that stays

There is no target board, and the project is closed at `1.0.0` without one
([ADR-0006](adr/0006-scope-without-target-hardware.md)). This page is where that limit is written: risk by
risk, **what covers it, what that does not show, and what to run if you have the hardware**, so that nothing
is claimed beyond its evidence and whoever puts this on a board knows what they are taking on.

## What a release may claim

| | May say | Must not say |
|---|---|---|
| Every release, `1.0.0` included | The web side builds and passes its tests on x86-64 and, under `qemu-user`, on armv7 and aarch64, with GCC and Clang, under ASan, UBSan and TSan. Its interfaces (HTTP API, WebSocket protocol, configuration schema, bridge contract) are versioned. It applies a resource profile to its own process, and the bridge never blocks the real-time side *in the tests that exercise it*. It is **designed** not to disturb a real-time side (no lock, allocation or I/O on the RT side; profiles; isolation steps in `deploy/`), with a harness to check it. | That it coexists with a real-time workload on a board, that a deadline is kept, or any latency, memory or throughput figure as a figure of the board. That TLS is done on the device. |

Said once, where every release says it: **this release was not run on a board** ([`release-limits.md`](release-limits.md), which is also in its notes).

A `1.x` release that includes a run of E7.4 (below) on a named board may say what that run showed, for
that board, and no more.

## Risk by risk

| Risk | What covers it | What that does not show | To close it (needs the hardware) |
|---|---|---|---|
| **The web side makes the real-time side miss its deadline** (the property the project is named for) | The harness, built and dry-run on a host ([`host-dry-run.md`](benchmarks/host-dry-run.md)): two measurements, load, stress, an evaluator with tests. By design the bridge has no lock, allocation or I/O on the RT side, and the tests check what they can (counters, saturation by rejecting). | Any number. A shared virtual machine's own jitter (14 to 27 ms worst cycle with the web side stopped) is larger than any effect. `qemu-system` timing is emulated. | The procedure below, per profile. |
| **Memory ordering of the lock-free bridge** (SPSC ring, seqlock, triple buffer) on weakly ordered cores | Designed with explicit orderings; 32-bit atomics are asserted lock-free at build time (`test_platform`), on every architecture the CI builds; TSan on x86-64; stress under `qemu-user` armv7 and aarch64. | Real reordering. `qemu-user` on an x86 host does not reproduce it (roadmap §8), and TSan does not model fences well (roadmap §7, item 3). | The concurrent tests of the bridge (`test_spsc_ring`, `test_seqlock`, `test_triple_buffer`, `test_shm_bridge_reader`, `test_command_channel`, `test_shm_region`, repeated with `--gtest_repeat`) and `webhmi-bench-transport`, **natively** on the target cores, for hours. |
| **Resource application** (CPU affinity, scheduling policy, `nice`, limits) | Tested on a real process on the host and with a fake of the OS; the units are verified with `systemd-analyze verify` in CI. | That the units run under a real `systemd` with the limits enforced (`MemoryMax=`, `TasksMax=`), and the kernel command line and cpuset partition of [`deploy/README.md`](../deploy/README.md), which have not been run. | Install the units; start each profile; read back affinity, policy, `nice` and the cgroup limits from `/proc` and `/sys/fs/cgroup`; run the `isolcpus`/partition steps. |
| **Memory, size and latency of the server on the board's cores** | Executable size per architecture (armv7, aarch64, [ADR-0005](adr/0005-http-server-library.md)); RSS, latency and throughput on an x86-64 VM, which say what differs between the libraries. | RSS or latency of the board; the cost of a thread stack of 8 MiB of address space on a small board. | `scripts/bench-server.sh` and `scripts/bench-ws.sh` on the board; compare with the ADR's tables. |
| **The sandbox of the units** (`SystemCallFilter=`, `IPAddressDeny=`, `ProtectProc=` and the rest of E6.3) | Every directive is pinned by `test_deploy_units`; `systemd-analyze verify` finds none unknown and `security --offline` scores each unit 1.5 (CI); the 46 system calls the daemon makes, run under `strace -f` with the simulator, a login, the front end, a WebSocket and an audit log, are all in `@system-service`. | That the daemon **runs** under the sandbox. This build environment has no systemd as init, so no unit was started. A call that only a path not exercised makes (another C library, a failing disk, a newer kernel) would be refused with `EPERM`; `ProtectProc=` and `ProcSubset=` need systemd 247 and the board's may be older (it ignores them with a warning). | Start each unit, log in, open the page and the WebSocket, write the audit log, and read `journalctl -u` for `EPERM`/`denied`; `strace -f -c` the daemon on the board's libc and compare with `systemd-analyze syscall-filter @system-service`. |
| **TLS on the device** (D8) | Not built: termination at a proxy is the default ([ADR-0006](adr/0006-scope-without-target-hardware.md)). | The CPU and RAM cost of a handshake and a session on the board. | Measure it before deciding; an ADR of its own. |
| **A login on the board's cores** (E6.1) | PBKDF2-HMAC-SHA256 is our own code, held to the published vectors on x86-64 and, under `qemu-user`, on armv7 and aarch64; only one login is computed at a time and a client that fails is throttled, and the iterations are stored with each hash and picked by `webhmi-passwd --calibrate`. | How long a login takes on the SoC with the default of 600 000 iterations (seconds on a slow core, with the thread of the server held meanwhile) and what it does to a real-time deadline on a shared core. `qemu-user` timings say nothing. | `webhmi-passwd --calibrate 500` on the board, in the profile and with the load of the procedure below; make the credentials with the count it gives; log in while the harness runs and read the latency. |
| **A command, with the real real-time process** (E6.6) | The command channel is validated on both sides, the endpoint is held to it by tests against the real reader and against the shared-memory simulator, and a real browser sends one that the simulator carries out (end to end, host, armv7 and aarch64 under QEMU). | That a real RT thread takes a command inside its cycle and that the web side's sending cannot delay it: the simulator follows the rules and is not the product's RT code. | Run the procedure below with commands sent at the maximum rate the endpoint accepts, and read the RT side's latency and its `commands_rejected`. |
| **The packages on the board** (E9.1) | A `.tar.gz` and a `.deb` per architecture, unpacked into a root file system and run from there under `qemu-user` (`webhmid --version`, `--print-config`), and compared with the list of what they may contain (`scripts/check-package.sh`); the `Depends:` of the `.deb` are held to the symbols the programs use. | That they install and run on the board's image: they are built with GCC 13 against glibc 2.39 and need `libc6 >= 2.38` and `libstdc++6 >= 13.1`; an older C library fails at the first start. They are not signed. | `apt install ./webhmi-arm-rt_<version>_<arch>.deb` (or the tarball into the image) and `webhmid --version` on the board; with an older image, build from source with its toolchain (`deploy/README.md`). |
| **`PREEMPT_RT` on the board's kernel** (D6) | Nothing. | Whether the SoC's kernel is preemptible enough for the deadline, with or without the web side. | `uname -v` shows `PREEMPT_RT`; the baseline run of the procedure below fails first if it is not. |

## The procedure of E7.4, per profile (open validation)

It is not a gate of the project and nothing waits for it: whoever has a board can run it, and its
result is a document and, if it changes anything, a `1.x` release. For `dedicated`, `shared` and
`minimal`, on the board, in this order:

1. **Prepare.** A kernel with `PREEMPT_RT` (`uname -v`); the command line and the cpuset partition of
   [`deploy/README.md`](../deploy/README.md) for the CPUs the real-time side takes; `cyclictest`
   (rt-tests), `wrk` and `stress-ng` installed; a `RelWithDebInfo` build of `webhmid`,
   `webhmi-rt-sim`, `webhmi-rt-eval` and `webhmi-ws-load`, native or cross-built.
2. **Agree the thresholds with the real-time side**, not with the defaults: the deadline is the real
   cycle's (`--deadline-us`), and so are the growth over the baseline allowed (`--max-delta-us`) and
   the 99.9th percentile (`--max-p999-us`). Write them down before the run.
3. **Run it for hours** (4 hours per profile is a place to start; a worst case that happens once an
   hour is what a 60-second run cannot see):

   ```console
   $ tests/rt/run-validation.sh --build-dir build --out docs/benchmarks/raw/<hardware>/<profile> \
         --profile <profile> --duration 14400 --stress medium \
         --rt-cpus <cpus> --web-cpus <cpus> \
         --deadline-us <real deadline> --max-delta-us <agreed> --max-p999-us <agreed>
   ```

   Add `--ws-url ws://<host>:<port>/api/v1/telemetry` and `--ws-clients` with the number the profile
   admits (`telemetry.max_websockets`): the telemetry is part of what the web side does under load, and
   `webhmi-ws-load` reads it as the clients of a page would.
4. **Read the baseline first.** The run makes the baseline (the real-time side and the stress, with no
   web side) before the loaded one. If the baseline already misses the deadline, the board, the kernel
   or the isolation is the problem and the web side has not been tested: fix that first.
5. **Record** in `docs/benchmarks/<hardware>.md`: the board and its SoC, the kernel version and
   configuration, the command line, the CPUs of each side, the load, the three thresholds, the figures
   and the verdict (the evaluator's text and exit status), and the manifest the script writes. The raw
   output stays out of git (`docs/benchmarks/raw/` is ignored).
6. **If a profile fails**, the result is the finding: the numbers say which of the deadline, the growth
   or the 99.9th percentile broke, and the profile's `nice`, CPU share and thread count are what to
   change, then run again.

## Substitutes, if a machine is at hand

None of these validates the product. Each is a step that is free to take if the machine exists, with what
it would and would not show:

* **Any native aarch64 Linux machine** (a single-board computer, an Apple-silicon machine running a Linux
  VM, an arm64 CI runner if the repository's plan has one: check). Run the concurrent tests of the bridge natively
  for hours. Shows ordering bugs of the AArch64 memory model that `qemu-user` cannot. Not armv7 (many
  cores, Apple's among them, have no AArch32), and not the target's cores.
* **A bare-metal x86-64 machine with a `PREEMPT_RT` kernel** (not a virtual machine), with the CPUs
  isolated as in `deploy/README.md`. Run the procedure above for the **delta against the baseline**
  only. It shows whether the *mechanisms* (isolation, priorities, no shared lock, no page faults on the
  RT side) hold. It understates the contention of a SoC's shared caches and memory bus, and says nothing
  of the absolute deadline.
* **A real `systemd`** (any Linux host with root, including a CI runner): start the units of `deploy/`
  and read the limits back. Part of E6.3, where the runner allows it.
