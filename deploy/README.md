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
│   ├── examples/cpu-affinity.conf    a drop-in: which CPUs the web side may use
│   └── examples/proxy-on-another-host.conf   a drop-in: the address of a proxy that is not on this machine
└── etc/webhmi.json                   the configuration file the units read
```

## Installing

**From a package** (the release has one `.tar.gz` and one `.deb` for armv7 and for aarch64,
[ADR-0009](../docs/adr/0009-versions-freeze-packages-and-release.md)). Both hold the same files: the daemon
and `webhmi-passwd` in `/usr/bin`, the three units in `/usr/lib/systemd/system`, the front end in
`/usr/share/webhmi/web`, the example configuration in `/etc/webhmi/webhmi.json`, and the documents and
licences in `/usr/share/doc/webhmi`.

```console
# apt install ./webhmi-arm-rt_1.0.0_armhf.deb                          # a Debian-based board
# tar -xzf webhmi-arm-rt-1.0.0-armv7.tar.gz -C /path/to/rootfs --no-overwrite-dir   # an image
```

The `.deb` keeps the administrator's `/etc/webhmi/webhmi.json` when it is upgraded (it is a
conffile); the tarball replaces it, as unpacking over a file does. Neither creates the user nor starts
anything: **a real-time board does not get a service started by an installation**.

**The C library.** The packages are built with GCC 13 against glibc 2.39, and need on the board
`libc6 >= 2.38` and `libstdc++6 >= 13.1` (the `.deb` says so, and a script holds that to what the
programs use). An older image builds from source with its own toolchain, which is what the install
rules are for:

```console
$ cmake -S . -B build -DCMAKE_INSTALL_PREFIX=/usr -DWEBHMI_WEB_DIST=web/dist   # npm run package in web/ first
$ cmake --build build
$ DESTDIR=/path/to/rootfs cmake --install build --prefix /usr
```

Give `DESTDIR`: the configuration goes to the `/etc` of the machine that runs it (absolute: the units read
`/etc/webhmi/webhmi.json` whatever the prefix is), and the units name `/usr/bin/webhmid`, so the prefix is
`/usr` or their `ExecStart=` is changed with a drop-in. `cpack` makes the packages, and refuses a tree that
was not configured for `/usr`. What is installed and nothing else is checked by
`scripts/check-package.sh` (a test for the staging tree, in the release for each package).

**By hand**, the same files:

| From | To |
|---|---|
| `build/webhmid`, `build/webhmi-passwd` | `/usr/bin/` |
| the unit of the profile that fits | `/etc/systemd/system/` (or the image's `/usr/lib/systemd/system/`) |
| `etc/webhmi.json` | `/etc/webhmi/webhmi.json` |
| `web/dist/` (`npm run package`) | `/usr/share/webhmi/web/` |

Then a user and a group, `webhmi` (`useradd --system --user-group --no-create-home --shell /usr/sbin/nologin webhmi`),
and `systemctl enable --now webhmid-shared.service`. One unit is
enabled, not several: they all listen on the same port and read the same region.

**The shared-memory region.** `webhmid` opens the region of the real-time process for reading and
for writing (the command channel), so the real-time process has to create it readable and writable
by the group `webhmi` (`CreateOptions::mode = 0660`, `group_id` the id of that group) and not with
the default 0600 of two processes of one user. The web side starts without it and shows
`rt.state: "disconnected"` until it appears.

**The address.** Every profile listens on `127.0.0.1`, and the daemon does not start with
`auth.mode: "none"` on any other address. Reaching the HMI from the network goes through a proxy that
terminates TLS (below), or is a decision that asks for a login and the names the server answers
to (`auth.mode: "password"`, `server.allowed_hosts`), and the daemon then warns that the password
travels in clear.

## Who may ask, and the proxy in front

The daemon has no TLS of its own ([ADR-0006](../docs/adr/0006-scope-without-target-hardware.md)) and asks
for a login ([ADR-0008](../docs/adr/0008-authentication-sessions-and-commands.md)). In front, on the same
machine, a proxy terminates TLS; the daemon stays on the loopback.

1. **Make the users**, owned by the user the daemon runs as, not readable by anyone else (the daemon
   refuses a file that is not):

   ```console
   # webhmi-passwd --user ana --role operator --calibrate 800 >> /etc/webhmi/users
   # chown webhmi:webhmi /etc/webhmi/users && chmod 600 /etc/webhmi/users
   ```

   `--calibrate MS` picks the iterations of the hash for about that time on this board. A check of a
   password is that long of work for one core, and only one is made at a time.

2. **Tell the daemon** (`/etc/webhmi/webhmi.json`): who may ask, the name the clients type, and that
   the connections come from a proxy on this machine, so that the client's address is the proxy's
   `X-Forwarded-For`:

   ```json
   {
     "server": { "allowed_hosts": ["hmi.example"], "trust_forwarded_for": true },
     "auth": { "mode": "password", "credentials_file": "/etc/webhmi/users" }
   }
   ```

   `auth.cookie_secure` stays on: the browser talks TLS to the proxy, and the session cookie is
   `Secure`, `HttpOnly` and `SameSite=Strict`.

3. **Configure the proxy.** What the daemon needs from it, whichever it is:

   * terminate TLS, and add `Strict-Transport-Security` (the daemon does not: it does not know of the
     TLS);
   * **keep `Host`** as the client sent it. The daemon refuses a `Host` that is not in
     `allowed_hosts` (403): that is what stops a page of another site from reaching the device by
     pointing its own name at it, and a proxy that rewrites `Host` to `127.0.0.1:8080` would defeat
     it (and be refused if the list does not have it);
   * pass the client's address in `X-Forwarded-For`. The daemon reads the **last** entry, the one the
     proxy appended, and only from a connection from the loopback; what the client wrote first is
     never believed;
   * pass `Origin` as it came (the daemon compares it with `Host`, the scheme aside), and keep the
     `Cookie` header;
   * upgrade `/api/v1/telemetry` to a WebSocket, with a read timeout **longer than the session's idle
     time** (`auth.session_idle_s`, 900 by default), because a stream that is paused (the real-time side
     stopped) is silent and the proxy would otherwise end it after its default minute.

   nginx:

   ```nginx
   server {
       listen 443 ssl http2;
       server_name hmi.example;
       ssl_certificate     /etc/ssl/hmi.example.pem;
       ssl_certificate_key /etc/ssl/hmi.example.key;
       add_header Strict-Transport-Security "max-age=31536000" always;

       location / {
           proxy_pass         http://127.0.0.1:8080;
           proxy_http_version 1.1;
           proxy_set_header   Host $host;
           proxy_set_header   X-Forwarded-For $remote_addr;   # replaces what the client sent
       }
       location /api/v1/telemetry {
           proxy_pass         http://127.0.0.1:8080;
           proxy_http_version 1.1;
           proxy_set_header   Host $host;
           proxy_set_header   X-Forwarded-For $remote_addr;
           proxy_set_header   Upgrade $http_upgrade;
           proxy_set_header   Connection "upgrade";
           proxy_read_timeout 3600s;                          # more than auth.session_idle_s
       }
   }
   ```

   Caddy (which keeps `Host`, adds the client to `X-Forwarded-For`, upgrades WebSockets and has no
   read timeout of its own):

   ```caddyfile
   hmi.example {
       header Strict-Transport-Security "max-age=31536000"
       reverse_proxy 127.0.0.1:8080
   }
   ```

4. **What the daemon owes the proxy is tested** (`tests/unit/test_daemon.cpp`, `test_http_guard.cpp`):
   `Host` is checked by name and not by port, the last `X-Forwarded-For` entry is the client's and only
   when the peer is the loopback and the setting is on, `Origin` of the page's own host is let through
   and any other is not, an upgrade has the same checks as a request, and a connection ends with its
   session.

What is not covered, and is the proxy's: TLS itself, HSTS, limits of the rate of requests, and the
protection of the proxy's own port. The daemon throttles the logins by client address (five failures,
then a wait that doubles to a minute); behind a proxy that does not pass the client's address every
client is one, which is conservative.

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

### The sandbox

Every unit runs the daemon with:

* **no privileges**: not root (`User=webhmi`), `NoNewPrivileges`, an empty capability bounding set, no
  SUID/SGID files created (`RestrictSUIDSGID`), no real-time scheduling (`RestrictRealtime`), no
  namespaces (`RestrictNamespaces`), no memory that is writable and executable
  (`MemoryDenyWriteExecute`) and one system-call architecture;
* **a read-only system**: `ProtectSystem=strict`, no home, a private `/tmp`, no kernel tunables,
  modules, logs or cgroups, no clock or hostname to change, `/proc` showing only the daemon's own
  processes (`ProtectProc=invisible`, `ProcSubset=pid`; a systemd older than 247 ignores both with a
  warning). Writable: `/dev/shm`, which is the bridge, and `/var/log/webhmi` (`LogsDirectory=`, mode
  0750), which is where `audit.path` goes: set it to `/var/log/webhmi/audit.log`. Files it creates
  are `0600` (`UMask=0077`);
* **a system-call filter**: `SystemCallFilter=@system-service`, which refuses with `EPERM` (not a
  signal: a library that tries a newer call falls back to an older one). It is not a guess: the
  daemon was run under `strace -f` with the simulator, a login, the front end, an audit log and
  telemetry, and every call it made is in the group (`systemd-analyze syscall-filter @system-service`
  lists them). Whoever adds a call the group does not have, or runs the daemon on another C
  library, repeats that run;
* **a network that is the machine's own**: only `AF_INET`, `AF_INET6` and `AF_UNIX`, and
  `IPAddressDeny=any` with `IPAddressAllow=localhost`, which is what a daemon behind a proxy on the
  same machine needs. A proxy on another one is a drop-in that adds its address
  (`examples/proxy-on-another-host.conf`);
* **no device nodes** but the usual ones (`DevicePolicy=closed`). `PrivateDevices=` and
  `PrivateUsers=` are left out: the first gives the service a `/dev` of its own, and the bridge is a
  file of the shared `/dev/shm`; the second makes the owners of the files the daemon checks (the
  users file) look like somebody else's.

`systemd-analyze security --offline` scores each unit at **1.5** (0 is nothing exposed, 10 all of it;
before E6.3 it was 4.6). What is left is what the daemon is for: the network of the host, the users it
runs beside, and `localhost` as the one allowed address.

## What is checked, and what is not

* **In CI, on every change:** `scripts/verify-units.sh` runs `systemd-analyze verify` on every unit,
  with and without the drop-ins, scores it with `systemd-analyze security --offline` and fails above
  2.0 (systemd 254 or later), and fails on *any* output of `verify`, because systemd only warns about an
  unknown directive or a value out of range and then exits 0 (a directive that is ignored is a limit
  that is not there). `tests/unit/test_deploy_units.cpp` keeps the units consistent with the
  profiles: the niceness is the profile's, the descriptors and tasks leave the room the daemon needs
  and not four times more, a smaller profile never gets more than a larger one, nothing offers a
  real-time policy, a capability or root, every directive of the sandbox is there, and the
  configuration file is valid under every profile.
* **Not checked here:** that the units *run* on a real systemd, on a board, with the real-time
  side: this environment has no systemd as init, so the filter was checked against the calls the daemon
  makes (above), not by running the service under it. `verify` was run with systemd 255, which is what CI has; `AllowedCPUs=` needs 244 or later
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
