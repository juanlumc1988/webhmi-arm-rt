# ADR-0002: RT <-> web transport: shared-memory rings

- Status: accepted
- Date: 2026-11-30
- Decides: D7 of [`docs/roadmap.md`](../roadmap.md)

## Context

The real-time process and the web process have to exchange telemetry, commands
and latest-value snapshots without the web side ever delaying the RT side
(sections 3 and 4.2 of the scope). The scope names two candidates and says to
decide after measuring:

- a lock-free SPSC ring in POSIX shared memory (`shm_open` + `mmap`), with a
  seqlock or a triple buffer for latest-value data;
- "a simpler alternative if the rate is low": a non-blocking UNIX socket, the RT
  side using `MSG_DONTWAIT` and preallocated buffers.

## Decision

The bridge uses **shared memory**: SPSC rings for the event streams (telemetry,
commands) and a seqlock and a triple buffer for the latest-value channels
(status, setpoints), as implemented in `include/webhmi/bridge/`. A UNIX socket
is not used.

## Evidence

`webhmi-bench-transport` times the producer's call alone, one 24-byte event at a
time, 200000 events per scenario, with the consumer in another thread. Three runs
on one host; each cell is the range over them, in nanoseconds. Percentiles are
upper bounds, within a factor of two.

| transport | consumer | outcome | count | mean | p50 | p99 | p99.9 | max |
|---|---|---|---|---|---|---|---|---|
| shm ring | draining | accepted | 179k-199k | 176-360 | 255-511 | 511-1023 | 1023 | 37k-445k |
| unix socket | draining | accepted | 172k-193k | 1035-1468 | 1023-2047 | 4095 | 16k-33k | 285k-2.4M |
| shm ring | stalled | accepted | 1024 | 34-36 | 31 | 63-255 | 1.7k-2.0k | 1.7k-2.3k |
| unix socket | stalled | accepted | 278 | 862-917 | 1023 | 8191 | 13k-18k | 13k-18k |
| shm ring | stalled | refused (full) | 199k | 23-25 | 31 | 31 | 63 | 20k-41k |
| unix socket | stalled | refused (full) | 200k | 139-154 | 255 | 255 | 2047 | 24k-737k |

Reading it:

- Accepting an event costs the ring about a fifth of what it costs the socket on
  average, and the gap widens in the tail: the socket's p99.9 is 16-33 us and its
  maximum reaches milliseconds, because every send enters the kernel. The ring
  never does.
- Both are non-blocking and both lose events when the consumer stops. The ring's
  refusal is a counter increment (about 25 ns); the socket's is a system call
  that fails with `EAGAIN` (about 150 ns, with a long tail).
- The socket buffer held 278 events before refusing, against the ring's 1024.
  That can be raised with `SO_SNDBUF`; the ring's size is a parameter of the
  region.

## Consequences

- The RT side's calls into the bridge are wait-free and make no system call. A
  stalled or dead web process costs it a counter, never time.
- Both processes must be able to map the same memory: the same machine, and in a
  containerised system a shared `/dev/shm` or a bind-mounted file. A socket
  would cross that boundary more easily. The region carries a magic, a version
  and a layout that is validated on attach, to make the sharing safe to rely on.
- The contract (`contract.h`) is now an interface between processes, and
  changing it means a version bump and a coordinated deployment. A socket
  protocol would need that too, but would at least let a receiver reject a
  message instead of reading a mismatched struct.
- Debugging is harder than with a socket: there is no `strace` of the traffic.
  The ring and the simulator expose counters (drops, high-water mark) for it.

## What this does not show

- It measures the RT side as a **producer**. The commands travel the other way,
  where the RT side is the consumer, and its cost there (a ring pop against a
  `recv` system call) was not measured. The argument is the same, but it is an
  argument, not a number.
- One general-purpose host, in a container, with a general-purpose kernel and no
  isolated cores. The absolute figures belong to that host, and the maxima include
  the process being scheduled out. The comparison between the two is what
  carries over, not the nanoseconds.
- No contention from other load on the machine.

Both gaps are for E7: run `webhmi-bench-transport` on the target hardware, with
an RT kernel, under the load of section 7.4. This decision should be reopened if
the ring's advantage there is not clear, or if the deployment cannot share
memory between the two processes.

## Reproducing

```console
$ cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release
$ cmake --build build-release -j
$ build-release/webhmi-bench-transport --ops 200000
```
