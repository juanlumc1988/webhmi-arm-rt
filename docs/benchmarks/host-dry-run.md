<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# RT validation, dry run on a host (E7.3)

**This validates nothing about the product.** It is the run of the harness of E7.1 and E7.2 on a
machine that is not the target, to debug the scripts and to see what the numbers look like before the
hardware exists (roadmap E7.3). Whether the web side keeps the real-time side's deadline is decided
only by E7.4: on the board, per profile, for hours, with the real real-time process.

## Where, and what that is worth

| | |
|---|---|
| Machine | a virtual machine, 4 vCPUs, x86-64 |
| Kernel | Linux 6.18, `PREEMPT_DYNAMIC`, **not** `PREEMPT_RT` |
| Real-time side | `webhmi-rt-sim` at 1 ms, and `cyclictest` (SCHED_FIFO 80, memory locked, 1 ms) on CPU 3 |
| Web side | `webhmid` of each profile, and its load, on CPUs 0 to 2 |
| Load | `wrk` on `/api/v1/status`, 8 connections (4 for `minimal`: what it admits); `stress-ng` medium (2 CPU workers, 1 memory of 128 MiB, 1 I/O) on CPUs 0 to 2 |
| Build | RelWithDebInfo, gcc 13 |
| Duration | 60 s each of the two measurements, per profile, about 60,000 cycles each |

A virtual machine on a shared host is a bad place to measure latency, and this one shows it: with
**nothing but the stress** running, the worst cycle of `cyclictest` is 14 to 27 ms and its 99.9th
percentile is up to 27 ms, because the host takes the CPU from the machine now and then. The web side
cannot be told apart from that, and the numbers below are not to be read as its cost.

## Command

```console
$ tests/rt/run-validation.sh --build-dir build --out docs/benchmarks/raw/host-dry-run/shared \
      --profile shared --duration 60 --stress medium --deadline-us 1000 --max-delta-us 500 \
      --max-p999-us 500
```

Each run makes the baseline (the real-time side and the stress), then the loaded run (the same, plus
`webhmid` and `wrk`), and `webhmi-rt-eval` judges the two. The raw output of each run (the two
`cyclictest` JSON files, the verdict, `wrk`'s output, the logs and a manifest) is in
`docs/benchmarks/raw/`, which is not in git.

## Results

Latencies in microseconds; "without" is the run without the web side, "with" the run with it.

| Profile | Max without / with | 99.9th without / with | Average without / with | `wrk` | Verdict at 1000 us, +500 us, p99.9 500 us |
|---|---|---|---|---|---|
| `dedicated` | 13,914 / 31,523 | 13,914 / 909 | 48.2 / 36.7 | 24,619 req/s, p50 151 us, p99 30 ms | FAIL: deadline, growth, p99.9 |
| `shared` | 26,978 / 13,151 | 26,978 / 13,151 | 48.2 / 39.9 | 6,165 req/s, p50 0.90 ms, p99 183 ms | FAIL: deadline, p99.9 |
| `shared`, again | 13,975 / 5,373 | 924 / 768 | 46.6 / 38.0 | 7,257 req/s, p50 0.76 ms, p99 173 ms | FAIL: deadline, p99.9 |
| `minimal` | 16,797 / 16,466 | 799 / 650 | 43.7 / 43.3 | 1,072 req/s, 8 connections on a cap of 4 | FAIL: deadline, p99.9 |

(`minimal` was run asking for 8 connections, which it admits 4 of: the others are closed at once, by
design, and `wrk` counted 218,803 read errors; the script said that the load was not what it had been
asked to be, and its default is now the 4 that the profile admits. The two rows of `shared` are the
same configuration, run twice.)

## What it shows

* **The harness works, end to end.** The two measurements, the load, the stress, the evaluator, the
  verdict as text and as JSON, and the exit status (1: the deadline was not kept) behave as promised, and
  a load that did not do what it was asked is said so.
* **The host decides, not the web side.** The same configuration run twice (`shared`) gives a worst
  cycle of 26,978 us and of 13,975 us without the web side: a spread bigger than any effect that could be
  attributed to it. Of the four runs, the worst cycle was bigger with the web side in one and smaller in
  three. No conclusion about its cost can be drawn here.
* **The average goes down with the web side up** (by 8 to 11 us in three of the four): a machine that is
  busy keeps its CPUs out of their deepest idle states, which cost a wake-up. A different thing from a
  better web side, and one to remember when the baseline on the board is taken: the same background load
  has to be in both runs, as it was here.
* **The profiles do what they say with the CPU.** At nice 10 against `stress-ng` at nice 0 on the same
  CPUs, `shared` serves a quarter of what `dedicated` does (6,000 against 24,600 requests a second) and
  its tail is long (99th percentile 180 ms): the web side gives way, which is the point of the profile,
  and what the hardware run has to show is that the real-time side does not notice.
* **The limits of the thresholds.** 1 ms is a deadline for the board; on this host it fails whatever runs
  next to it, which is why every verdict above is FAIL, and why the deadline is a parameter and not a
  constant.

## Not done here

* The WebSocket clients: the daemon had no WebSocket endpoint when this was run (E4, M5, added it at
  `/api/v1/telemetry`; `webhmi-ws-load` has since been run against it, 16 clients at 50 Hz, with no
  failure). `run-validation.sh` takes `--ws-url` and `--ws-clients`, and the runs above have none.
* A run on a `PREEMPT_RT` kernel, or on an isolated CPU (`isolcpus`, a cpuset partition): the machine has
  neither. Both are part of E7.4, with the kernel command line of `deploy/README.md`.
* Hours of running. A 60-second run cannot see a worst case that happens once an hour, and the
  worst case is what a deadline is about.
