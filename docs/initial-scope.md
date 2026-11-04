# Embedded web interface for an ARM device with real-time coexistence

> Context document for starting a Claude Code session on GitHub.
> Status: **idea / preliminary design**. No hardware defined yet. Date: 2026-11-04.
> Author: Juanlu (embedded software engineer, C/C++, ARM, embedded Linux).
> English translation of the original Spanish document. Section numbering is
> unchanged because the roadmap cites it ("§n"). The only change of content is
> the repository name in §13.

---

## 1. Summary

An ARM device running embedded Linux serves a **web interface (HMI)** to any browser on the network, with nothing to install on the client. The central, distinguishing goal is that **the web server must not compromise the deadlines of the real-time processes** running on the same machine, and that its resource consumption is **configurable** depending on whether there are RT workloads.

Engineering preferences: **well-known, robust, concise solutions with unit tests**. Proven technology over innovative technology. Modern C++ (C++11/14/17/20) is welcome as long as it does not compromise portability to the ARM toolchain.

## 2. Web context clarification (to avoid carrying confusion along)

- **React**: a front-end library (browser). **Next.js** is a meta-framework on top of React.
- **Django**: a Python back-end framework (not front end). **FastAPI**: a Python back end for APIs, on the rise.
- **Node.js**: a JavaScript runtime outside the browser, not a framework. Frameworks on top of Node: Express, Fastify, NestJS.
- For this project **neither Node nor Python is needed on the device**: the back end is native C/C++ and the front end is static (compiled HTML/JS), served from the device itself or from a lightweight server.

## 3. Goals and non-goals

**Goals**
1. Serve a static front end and an API (REST/JSON + WebSocket for telemetry) from the device.
2. Isolate the web server from the RT domain: no jitter and no appreciable extra latency in RT tasks.
3. **Configurable resource profiles** (see §6) to adapt to the existing RT load.
4. Reproducible cross-compilation to ARM (CMake + toolchain file) and tests that run on host and in QEMU.
5. Reasonable basic security (TLS, authentication, limits).

**Non-goals (for now)**
- Certifiable hard real-time guarantees, or use in safety-critical functions.
- A UI framework of our own. The front end is a standard, decoupled web project.
- Direct exposure to the internet without a proxy/VPN/firewall.

## 4. Proposed architecture

```
        Browser (local network)
               │  HTTPS / WSS
               ▼
   ┌──────────────────────────┐   "housekeeping" cores (non-RT)
   │  WEB process (SCHED_OTHER)│
   │  - HTTP/WS server         │
   │  - REST API (JSON)        │
   │  - static front end       │
   └─────────────▲────────────┘
                 │  decoupled IPC (see 4.2)
   ┌─────────────┴────────────┐   isolated core(s)
   │  RT process(es)          │
   │  (SCHED_FIFO/DEADLINE)   │
   │  - control / acquisition │
   └──────────────────────────┘
```

### 4.1 Key decision: **separate processes**, not threads in the same process
- Allows **different** priorities, CPU affinity, cgroups and memory limits, and allows monitoring/restarting the web side without touching the RT side.
- A failure, leak or stop of the web side never brings down the control loop.

### 4.2 RT ↔ Web bridge (the most delicate point)
Rules for the RT side:
- **Never** block on a mutex shared with the web process; **never** `malloc/new` or network/disk I/O on the RT path.
- Prefer **lock-free** structures: an SPSC ring buffer in POSIX shared memory (`shm_open` + `mmap`) for events/telemetry, and a **seqlock** or double buffer for "latest value"/snapshots.
- Web → RT commands: a reverse SPSC queue, with validation and explicit saturation (drop or reject, never block).
- If a mutex between different priorities is needed somewhere: `PTHREAD_PRIO_INHERIT` and minimal critical sections (to avoid priority inversion).
- A simpler alternative if the rate is low: a non-blocking UNIX socket, with the RT side using `MSG_DONTWAIT` and preallocated buffers. Decide after measuring.

Data contract: define the shared structures as **fixed-layout PODs** (`static_assert` on size/alignment, versioned in the header) and document them.

### 4.3 API towards the browser
- **REST/JSON**: configuration, status, one-off commands, version, health.
- **WebSocket** (or SSE if only unidirectional): periodic telemetry, with a **limited and configurable** rate.
- API schema described in **OpenAPI** (or JSON Schema) as the source of truth, with contract tests.
- Possible synergy (an idea, not a requirement): the **Bridgefex** generator could emit a JSON/OpenAPI schema from the `.h` files. Only explore if it fits.

## 5. HTTP server choice (to be decided with a spike)

| Option | Model | Licence | Notes |
|---|---|---|---|
| **cpp-httplib** | Header-only C++11, thread pool | MIT | Very simple. The pool is configurable at compile time (`CPPHTTPLIB_THREAD_POOL_COUNT`) and can be replaced by our own task queue at run time. TLS via OpenSSL. Note: the static-file serving methods are not thread-safe according to its README. |
| **Mongoose** (Cesanta) | C, **single-threaded asynchronous** event loop | GPLv2 / commercial | Very small footprint; fits well with "one thread pinned to one core". **Check the current licence** before adopting it in a commercial product. |
| **Boost.Beast / Asio** | C++, asynchronous | BSL | Fine control, more code and dependencies. |
| **Drogon / Crow** | C++, full frameworks | MIT / BSD | More features, more footprint; evaluate whether it pays off. |

Starting criterion: a **single-threaded/event-loop server (or a small, configurable pool) pinned to non-RT cores**. Run a spike comparing cpp-httplib vs Mongoose, measuring RAM, binary size, request latency and, above all, **impact on RT latency** (§7).
Our own `IHttpServer` abstraction must allow swapping the implementation without touching the application logic (it also makes testing easier).

## 6. Configurable resource profiles

Idea: a configuration file (YAML/TOML/JSON, validated at startup) selects a **profile** and allows overriding parameters. The same binary covers every case.

| Profile | When | What the web side does |
|---|---|---|
| **dedicated** | Cores to spare; RT is isolated | Larger thread pool; serves on non-isolated cores; high telemetry rate |
| **shared** (default) | RT present and medium resources | 1–2 threads, `SCHED_OTHER`, high `nice`, connection cap, moderate WS rate |
| **minimal** | Demanding RT, very tight CPU/RAM | 1 thread (event loop), very low maximum connections, low WS rate, precompressed front end, no TLS on the device if there is an upstream proxy |

Configurable parameters (minimum): number of threads, CPU affinity, scheduling policy/priority, `nice`, maximum number of connections and WebSockets, telemetry rate (Hz), maximum request/body size, buffer sizes, timeouts, memory limit, log level.

The **hard** limits must also be enforced from outside the application (defence in depth), e.g. with systemd/cgroups v2:
`CPUAffinity=`, `CPUQuota=`/`cpu.max`, `CPUWeight=`, `MemoryMax=`, `Nice=`, `TasksMax=`, `LimitNOFILE=`.
The systemd units per profile are generated or included in the repo.

## 7. Platform requirements for RT coexistence (researched)

> The hardware figures **have no universal minimum**: they depend on the RT load and the required deadline. What follows are verified principles and starting criteria to be validated by measurement on the real hardware.

### 7.1 Kernel
- **PREEMPT_RT has been merged into the mainline kernel since Linux 6.12** (merged on 20 Sep 2024), initially for **x86, x86_64, RISC-V and ARM64**. **32-bit ARM** (e.g. i.MX6 families) was not on that list: it will be necessary to check whether the vendor/BSP kernel includes the corresponding RT patch.
- It is a **soft but deterministic** real-time solution, not suitable for certifiable safety-critical functions (according to the sources consulted). For those cases a separate RTOS/co-processor is used.
- Config options to review: `CONFIG_PREEMPT_RT`, `CONFIG_NO_HZ_FULL`, `CONFIG_HIGH_RES_TIMERS`, `CONFIG_CGROUPS`/cpuset, and disabling whatever adds latency (heavy debugging, etc.).

### 7.2 CPU isolation (kernel documentation, `cpu-isolation`)
- Reference boot parameters: `nohz_full=<cpus> irqaffinity=<rest> isolcpus=managed_irq,<cpus>`. `nohz_full` requires `CONFIG_NO_HZ_FULL`, and a `nohz_full` CPU must run **a single task** for it to be useful.
- For scheduler isolation, the documentation recommends **cgroup v2 cpuset isolated partitions** (reconfigurable at run time) over `isolcpus=domain`.
- Move IRQs off the RT cores (`irqaffinity`, `/proc/irq/*/smp_affinity`).
- In the RT process: `mlockall(MCL_CURRENT|MCL_FUTURE)`, prefault the stack/heap, no page faults on the critical path.

### 7.3 Starting hardware criteria (engineering estimates, to be validated)
- **CPU**: ideally **≥2 cores** (one isolated for RT, another "housekeeping" for the system and web). With 1 core it is only possible with the web side at minimum priority, a light RT load and the `minimal` profile; more fragile. With ≥4 cores there is room for the `dedicated` profile.
- **RAM**: the C/C++ server itself takes little (on the order of hundreds of KB to a few MB); what weighs most is **TLS, per-connection buffers and the rest of the system**. Size it by counting maximum connections × buffers + TLS, and set `MemoryMax`.
- **Flash**: a minified, compressed static front end is usually small compared with the rest of the image; the server binary, from KB to a few MB depending on the option and TLS.
- **Network**: prefer Ethernet with an IRQ that can be assigned to a non-RT core. Beware of drivers/Wi-Fi that generate a lot of IRQ traffic.
- Consider a **reverse proxy/TLS termination outside the device** if the CPU is very tight.

### 7.4 Validation protocol (acceptance)
1. Baseline: `cyclictest` (rt-tests) on the system without the web side → maximum latency and percentiles.
2. With the web side active in each profile and **under load** (`wrk`/`hey`/a script with N clients + open WebSockets) and background stress (`stress-ng`).
3. Criterion: the maximum RT latency with the web side **does not exceed the defined RT deadline** (parametrisable) and the increase against the baseline stays below an agreed threshold. Run long enough (hours) to capture maxima.
4. Document results per profile and hardware in `docs/benchmarks/`.

## 8. Security (minimums)
- TLS (OpenSSL or mbedTLS depending on footprint) or termination at a proxy. Manageable certificates.
- Authentication (user/password with a suitable hash, or a token) and a session with expiry; CSRF/CORS configured; security headers.
- Limits: request size, connections per IP, basic rate limiting, timeouts. Strict validation of all input before passing it to the RT side.
- Principle of least privilege: the web process **without root**, minimal `CAP_*`, sandboxing with systemd (`ProtectSystem`, `NoNewPrivileges`, etc.).
- Audit log of the commands sent to the RT side.

## 9. Suggested repository structure

```
/
├─ CMakeLists.txt, cmake/toolchains/arm-*.cmake
├─ include/, src/
│  ├─ core/        # platform-independent logic (testable on host)
│  ├─ bridge/      # RT<->web bridge (SPSC, seqlock, shm)
│  ├─ http/        # IHttpServer + adapters (cpp-httplib, Mongoose...)
│  ├─ api/         # REST/WS routes, validation, schema
│  └─ config/      # profile loading/validation
├─ web/            # static front end (build -> dist/), API mock
├─ deploy/         # systemd units per profile, cgroups, cmdline examples
├─ tests/          # unit/, integration/, rt/ (cyclictest scripts)
├─ docs/           # architecture, benchmarks, decisions (ADR)
└─ .github/workflows/  # CI
```

## 10. Test strategy
- **Unit tests (GoogleTest)** on host: SPSC/seqlock bridge (including concurrent tests with ThreadSanitizer), configuration and profile validation, API parsing/validation, limits and saturation.
- **Fakes/mocks** for `IHttpServer` and for the RT side, so the logic is tested without network or hardware.
- **Integration**: real server on host against an HTTP/WS client; contract tests against OpenAPI.
- **ARM**: cross-compilation in CI and execution of the unit tests with `qemu-user` (or `qemu-system` for integration).
- **Sanitizers** (ASan/UBSan/TSan) in host CI; static analysis (clang-tidy, cppcheck).
- **RT** (on real hardware, manual or on a bench): `cyclictest` scripts + load per §7.4.

## 11. Plan by phases (for Claude Code)
1. **Phase 0 – Skeleton**: CMake, ARM toolchain, CI, GoogleTest, formatting/linters.
2. **Phase 1 – RT↔Web bridge**: SPSC + seqlock in shm, with exhaustive tests and TSan. RT-side simulator.
3. **Phase 2 – Server + minimal API**: `IHttpServer`, cpp-httplib adapter, status/config endpoints, minimal static front end.
4. **Phase 3 – Profiles and limits**: configuration loading, profiles, systemd/cgroups units, connection/rate limits.
5. **Phase 4 – WebSocket/telemetry** with limited rate and backpressure.
6. **Phase 5 – Comparative spike** (cpp-httplib vs Mongoose) with footprint and latency metrics.
7. **Phase 6 – Security** (TLS, auth, hardening) and deployment documentation.
8. **Phase 7 – RT validation** on real hardware and documentation of the results.

## 12. Open decisions / questions for when there is hardware
- SoC, number of cores, RAM, flash, and whether the BSP kernel supports PREEMPT_RT (ARM32 or ARM64?).
- Maximum deadline/jitter required by the RT processes and their frequency.
- Telemetry volume (variables, Hz, number of simultaneous clients).
- Isolated local network or reachable from other networks? Proxy/VPN available?
- Project licence? (It conditions the choice of Mongoose if the code is distributed.)
- Will the front end be React/Vite or something lighter (HTML + vanilla JS / Preact) to minimise flash and client CPU?

## 13. Repository

- **Final name: `webhmi-arm-rt`** (availability checked by the author on GitHub). The RT aspect is the project's differentiator and is reflected in the `-rt` suffix of the name, in the description and in the topics.
- **Description (EN, ≤350 characters):**
  `Embedded web HMI for ARM Linux devices, served by a lightweight C++ server that coexists with real-time workloads. Configurable resource profiles, lock-free RT↔web bridge, PREEMPT_RT-aware, with unit tests and ARM cross-compilation.`
- **GitHub topics (suggested):**
  `embedded`, `embedded-linux`, `arm`, `cpp`, `cpp17`, `hmi`, `web-hmi`, `real-time`, `preempt-rt`, `rtos-alternative`, `webserver`, `websocket`, `rest-api`, `lock-free`, `iot`, `industrial`, `cross-compilation`, `cmake`, `googletest`, `systemd`
  (maximum 20 on GitHub; lowercase with hyphens. Drop `cpp17` or `rtos-alternative` for a shorter set.)

## 14. Sources consulted
- PREEMPT_RT merged in Linux 6.12 (x86, x86_64, RISC-V, ARM64): https://www.phoronix.com/news/Linux-6.12-Does-Real-Time
- Industrial evaluation of PREEMPT_RT (soft RT, not suitable for safety-critical): https://industrialmonitordirect.com/blogs/knowledgebase/preempt-rt-linux-612-real-time-kernel-industrial-application-guide
- Kernel documentation, CPU Isolation (nohz_full, irqaffinity, isolcpus, isolated cpuset, mlock): https://kernelsources.org/source/xref/linux/Documentation/admin-guide/cpu-isolation.rst
- Mongoose (single-threaded asynchronous core, small footprint): https://git.nexlab.net/esp/mongoose/tree/8927c9d22b3ff9b9bdadabde18b1eb808a4cec16
- cpp-httplib (header-only, MIT, configurable thread pool): https://github.com/omjego/cpp-httplib
