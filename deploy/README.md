<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# Deployment

What the board needs to run the web side next to the real-time side: one systemd unit per
resource profile, the configuration file they share, and the settings of the kernel and the
cgroups that keep the web side off the CPUs of the real-time one.

```
deploy/
├── systemd/
│   ├── webhmid-dedicated.service     cores to spare, real-time side isolated
│   ├── webhmid-shared.service        real-time side present, resources medium (the default)
│   ├── webhmid-minimal.service       a demanding real-time side, little CPU and RAM
│   └── examples/cpu-affinity.conf    a drop-in: which CPUs the web side may use
└── etc/webhmi.json                   the configuration file the units read
```

## Installing

| From | To |
|---|---|
| `build/webhmid` | `/usr/bin/webhmid` |
| the unit of the profile that fits | `/etc/systemd/system/` (or the image's `/usr/lib/systemd/system/`) |
| `etc/webhmi.json` | `/etc/webhmi/webhmi.json` |
| `web/dist/` (`npm run package`) | `/usr/share/webhmi/web/` |

Then a user and a group, `webhmi`, and `systemctl enable --now webhmid-shared.service`. One unit is
enabled, not several: they all listen on the same port and read the same region.

**The shared-memory region.** `webhmid` opens the region of the real-time process for reading and
for writing (the command channel), so the real-time process has to create it readable and writable
by the group `webhmi` (`CreateOptions::mode = 0660`, `group_id` the id of that group) and not with
the default 0600 of two processes of one user. The web side starts without it and shows
`rt.state: "disconnected"` until it appears.

**The address.** Every profile listens on `127.0.0.1`. There is no authentication until M6, so
reaching the HMI from the network is a decision (`server.listen` in `/etc/webhmi/webhmi.json`, or a
reverse proxy that does the authentication), not a default.

## What each unit says, and why twice

The daemon puts its profile into effect itself (`docs/config/`: files, memory, thread stacks, CPUs, policy,
niceness, and a cap on connections). The unit asks the service manager for the same, so that the
hard limits hold even if the daemon does not (defence in depth), and adds what only a service
manager can: a share of the CPU (`CPUWeight=`, `CPUQuota=`), a ceiling on the memory the process
may really use (`MemoryMax=`), the number of threads (`TasksMax=`), and the sandbox.

| | dedicated | shared | minimal |
|---|---|---|---|
| `Nice=` (the profile's) | 0 | 10 | 19 |
| `CPUWeight=` (default 100) | 100 | 50 | 10 |
| `CPUQuota=` | none | 100% | 25% |
| `MemoryMax=` | 64M | 48M | 32M |
| `TasksMax=` (the daemon uses at most threads + WebSockets + 3) | 32 (23) | 16 (9) | 8 (5) |
| `LimitNOFILE=` (the daemon needs connections + 64) | 256 (128) | 128 (80) | 96 (68) |

The figures are where to start. They were not measured under real-time load: on an x86_64 host the
daemon of each profile, idle and holding the connections of its profile, was 5.3 to 5.4 MB resident,
with `threads + 2` threads and the connections plus four descriptors. They are tuned on the board
with the real real-time load (roadmap E7). `RLIMIT_DATA` (`resources.memory_limit_bytes`) is a limit
on address space, with the stacks of the threads, and is not the same as `MemoryMax=`, which is on
the memory in use.

The sandbox is `NoNewPrivileges`, no capabilities, a read-only system (`/dev/shm` stays writable:
it is the bridge), no home, a private `/tmp`, no kernel tunables, modules or cgroups, only IP and
Unix sockets, no real-time scheduling (`RestrictRealtime=`) and one syscall architecture. It is
the starting set; the hardening of M6 (E6) completes it and tests it on a real systemd.

## What is checked, and what is not

* **In CI, on every change:** `scripts/verify-units.sh` runs `systemd-analyze verify` on every unit,
  with and without the drop-in, and fails on *any* output, because systemd only warns about an
  unknown directive or a value out of range and then exits 0 (a directive that is ignored is a limit
  that is not there). `tests/unit/test_deploy_units.cpp` keeps the units consistent with the
  profiles: the niceness is the profile's, the descriptors and tasks leave the room the daemon needs
  and not four times more, a smaller profile never gets more than a larger one, nothing offers a
  real-time policy, a capability or root, and the configuration file is valid under every profile.
* **Not checked here:** that the units *run* on a real systemd, on a board, with the real-time
  side. `verify` was run with systemd 255, which is what CI has; `AllowedCPUs=` needs 244 or later
  and the board's systemd has to be checked against that. The units need the unified cgroup
  hierarchy (v2): on the legacy one `MemoryMax=` and `CPUWeight=` do not apply. The behaviour with
  the kernel options below is for the hardware gate (E7.4).

## Keeping the web side off the real-time CPUs

Three layers, each of which can be used without the others:

1. **Kernel command line** (the real-time side on CPUs 2 and 3 of a four-core board, the system and
   the web side on 0 and 1):

   ```
   nohz_full=2-3 irqaffinity=0-1 isolcpus=managed_irq,2-3
   ```

   `nohz_full` needs `CONFIG_NO_HZ_FULL`, and a CPU in it is only quiet if it runs a single task. The
   interrupts of the network card go to the CPUs of `irqaffinity=` (check `/proc/irq/*/smp_affinity`
   after boot: a driver can override it). The kernel documentation recommends the cgroup partition
   below over `isolcpus=domain` for isolating the scheduler.
2. **A cgroup v2 cpuset partition** for the real-time side (reconfigurable while running), with
   the cpuset controller enabled in the parent. By hand, to see it work:

   ```
   echo +cpuset > /sys/fs/cgroup/cgroup.subtree_control
   mkdir /sys/fs/cgroup/rt
   echo 2-3      > /sys/fs/cgroup/rt/cpuset.cpus
   echo isolated > /sys/fs/cgroup/rt/cpuset.cpus.partition
   cat /sys/fs/cgroup/rt/cpuset.cpus.partition               # "isolated", or "isolated invalid"
   echo "$RT_PID" > /sys/fs/cgroup/rt/cgroup.procs
   ```

   Under systemd the hierarchy is systemd's: do it in the real-time unit or slice (`AllowedCPUs=2-3`
   is the cpuset, and the partition is set in its `ExecStartPre=` or by the BSP), not by hand beside it.
3. **The web unit**, with `examples/cpu-affinity.conf` as a drop-in
   (`/etc/systemd/system/webhmid-<profile>.service.d/`): `CPUAffinity=` where it starts and
   `AllowedCPUs=` its cpuset, the same CPUs, and the same in `resources.cpu_affinity` of the
   configuration if it is set there (the daemon refuses to start if it cannot apply it, and checks
   by reading back that every CPU it was given exists).

These commands and parameters are from the kernel documentation (`admin-guide/kernel-parameters`,
`cgroup-v2`, `cpu-isolation`) and the starting document (§7.2); they have not been run on the
target and are validated by the protocol of §7.4 (cyclictest with and without load) on the board.

## Follow-ups

* E6: the sandbox completed and tested on a real systemd (`PrivateDevices=` and the rest need
  `/dev/shm` to be checked), authentication, TLS or a proxy.
* E7: the figures of the table, from measurements with the real-time side loaded.
* E9: the BSP recipe that puts these files where the table above says.
