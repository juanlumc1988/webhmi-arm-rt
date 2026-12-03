# ADR-0008: Authentication, sessions, hardening and the command endpoint

- Status: accepted
- Date: 2026-12-03
- Decides: the design of E6 (milestone M6). Follows from [ADR-0006](0006-scope-without-target-hardware.md)
  (D8: no TLS on the device, a proxy terminates it, the daemon listens on the loopback) and from the
  middleware chain of E2.6.

## Context

Until M5 the API is read-only (`/health`, `/version`, `/status`, and the telemetry WebSocket) and the daemon
trusts whoever can reach it. That was acceptable because it listens on `127.0.0.1` by default. M6 makes it
safe to put in front of other people and adds the one thing that changes the machine: a command from the
page to the real-time side. What is there already:

* A chain `audit -> limits -> auth -> router` (E2.6). `IAuthenticator` only has the mode `none`, and
  `audit_requests()` has no sink that writes anywhere.
* `bridge::CommandSender`: validates a command and queues it on the SPSC ring, or refuses it at once
  (`kInvalid`, `kFull`); it never blocks. It is **for one thread**, and it holds a pointer into the
  shared-memory mapping, which the reader replaces when the RT side restarts.
* The WebSocket hub asks the chain to admit an upgrade (`IWsHandler::admit`), so what is added to the chain
  covers it too.
* No TLS and no OpenSSL (D8), three profiles with 1, 2 and 4 serving threads, and a target of ARMv7 cores
  that may take seconds for what an x86 host does in milliseconds.

What an attacker of this device can be: a browser of the operator that visits another site (CSRF, DNS
rebinding of a page to `127.0.0.1`), a machine of the network if the daemon is exposed, a local process,
and a client that sends garbage. What is out of the model: someone who has the board, root on it, or
the proxy's certificate.

## Decision

### 1. Who may ask (E6.1)

`auth.mode` is `none` or `password`. A mode that is not known stops the daemon at start (that exists).

* **`none`**: nobody is asked. The identity of every request is *anonymous* with the role in
  `auth.anonymous_role`, **`viewer` by default**. A deployment where a proxy does the authentication sets it
  to `operator`, on purpose.
* **`password`**: every API request has a session, except `POST /api/v1/auth/login` and
  `GET /api/v1/health` (liveness: it says nothing more than "up"). The static files of the front end are
  public: they hold no secret, and the page has to load to show its login form.
* **Roles**: `viewer` may read; `operator` may also send commands. The table that says which role a
  method and path need is one function in one file, it **fails closed** (a route nobody listed needs
  `operator`), and a test walks every route of the router and of the OpenAPI document and checks that it
  answers 401 without a session unless it is one of the two public ones.
* **`Request` gets an `Identity`** (user, role, session id) that only the auth step writes. It is a typed
  field and not a header, so that a client cannot supply it.

### 2. Passwords, in the tree (E6.1)

* **PBKDF2-HMAC-SHA256** (RFC 8018), with SHA-256 (FIPS 180-4) and HMAC (RFC 2104) in `src/security/`, about
  200 lines, **checked against the published vectors** (FIPS 180-4, RFC 4231, RFC 7914 section 11) on every
  architecture the CI builds (the 32-bit ARM one under `qemu-user` among them), and against Python's
  `hashlib` for random inputs by a script. No OpenSSL or mbedTLS: this is the one reason TLS would bring a
  library in (D8), and it is not needed for this.
* **Random bytes** from `getrandom(2)`, with `/dev/urandom` where the C library has no wrapper. If neither
  gives bytes the operation fails and nothing is made with a weak value.
* **Comparison in constant time** of every secret value (a function that does not return at the first
  difference, in a translation unit of its own so that the optimiser cannot reduce it).
* **Credentials file** (`auth.credentials_file`), one line per user, `name:hash:role`, where hash is
  `pbkdf2-sha256$<iterations>$<salt, base64>$<hash, base64>`; `#` comments; at most 16 users and 64 KiB;
  name `[a-z0-9._-]{1,32}`; a salt of at least 16 bytes; **a floor of 100 000 iterations**, so that a file
  cannot weaken the scheme by what it says. The file must be a regular file that nobody but its owner (the
  service user, or root) can read or write, or the daemon does not start. It is read once at start: a change
  needs a restart.
* **`webhmi-passwd`** makes a line. The password comes from the terminal without echo or from standard input
  (`--stdin`), never from the command line (it would be in `ps` and in the shell's history). `--calibrate
  <ms>` picks the iterations that take about that long on the machine it runs on.
* **An unknown user costs the same as a wrong password**: a verification is done against a fixed hash with
  the largest iteration count of the file, and the answer is the same 401 `invalid_credentials`.

The cost is what it is, and it is a limit: on a Cortex-A7 600 000 iterations take seconds (the tool's
default is that, and `--calibrate` is for the board). The thread that serves a login is busy that long; with
the `minimal` profile that is the only thread. So **at most one verification runs at a time**: another login
that arrives meanwhile is answered 503 with `Retry-After: 1` at once, and does not wait holding a thread. That
serialisation is also the global limit on how many passwords can be tried.

### 3. Sessions (E6.1)

* A **token** is 32 random bytes in base64url. The server keeps `SHA-256(token)`, never the token, in a table
  of at most `auth.max_sessions` entries (8, 4 and 2 by profile). When it is full, expired sessions go
  first and then the least recently used one: a login is never refused for lack of room, and the cost is
  that a full table moves the oldest session out.
* **Expiry** on a monotonic clock (a board's wall clock jumps when it learns the time): `auth.session_idle_s`
  (900) since the last use, and `auth.session_max_s` (28 800) since the login, whichever comes first.
  Every authenticated request counts as use, and so does a message from the client on an open WebSocket (the
  page's pings), so that a page that only watches the telemetry is not logged out, though the absolute limit
  always is.
* **Transport**: a cookie `webhmi_session`, `HttpOnly; SameSite=Strict; Path=/api`, with `Secure` unless
  `auth.cookie_secure` is false (true by default: behind the proxy the browser speaks HTTPS). **Only the
  cookie**, not a bearer header: one way to authenticate is one to test. A tool uses the cookie with
  `Cookie:` (`webhmi-ws-load` gets `--header`).
* **Endpoints**: `POST /api/v1/auth/login` (`{"user","password"}` as `application/json`, at most 1 KiB, the
  password at most 256 bytes) answers `200 {"user","role","idle_timeout_s"}` and sets the cookie, 401, 429 or
  503; `POST /api/v1/auth/logout` clears it; `GET /api/v1/auth/session` answers the identity the request
  has (`{"user","role","auth":"none|password","idle_timeout_s"}`) and 401 if there is none: it is what the
  page asks first. In mode `none` there are no login or logout routes (404).
* **Brute force**: a key per client address (with a table of 256, least recently used out) counts
  consecutive failures. From the fifth, the answer is 429 with `Retry-After` of 1 s doubling to 60 s, **before
  any hash is computed**, so that it costs nothing; a success clears it. There is no lock per user name:
  an attacker could lock out the one they attack. Behind a proxy that does not pass the client's address,
  all the clients share one key, which is conservative; `server.trust_forwarded_for` (below) fixes that.
* **Sessions in memory**: a restart logs everybody out, and nothing is kept on disk.

### 4. What a browser can be made to do (E6.1)

* **`Host` allow-list** (against DNS rebinding, which a same-origin check alone does not stop, since the
  attacker's `Origin` and `Host` agree): `server.allowed_hosts`, by name and ignoring the port. Empty means
  `localhost`, `127.0.0.1` and `::1`, and it is **required when `server.listen` is not the loopback**
  (a validation error otherwise). A request with another `Host` is 403 `host_not_allowed`, in both modes.
* **`Origin`**: a request that is not GET or HEAD, or that asks for a WebSocket upgrade, and has an `Origin`,
  must have one that names the same host and port as `Host` (scheme ignored: the daemon does not know about
  the TLS in front of it) or that is in `auth.allowed_origins`; `Origin: null` is refused; 403
  `origin_not_allowed`. Browsers always send it on those requests; a request without it is not a browser's,
  and then the session cookie is still needed.
* **`Content-Type: application/json`** on every POST with a body, else 415. A cross-site form cannot send
  it, and a script that does needs a preflight that this server never answers.
* **No CORS**: the daemon sends no `Access-Control-*` header, ever. A page of another origin cannot read it.
* **Security headers on every response, errors and static files included**, added where the response
  does not have them: a CSP of `default-src 'none'; script-src 'self'; style-src 'self'; img-src 'self'
  data:; font-src 'self'; connect-src 'self'; base-uri 'none'; form-action 'self'; frame-ancestors 'none'`,
  `X-Content-Type-Options: nosniff`, `Referrer-Policy: no-referrer`, `X-Frame-Options: DENY`,
  `Cross-Origin-Resource-Policy: same-origin`. No HSTS: it is the proxy's, which knows there is TLS. The page
  has no inline script or style attribute, and the end-to-end test in a real browser is what shows that
  the CSP does not break it.
* **The chain**, outermost first: `forwarded -> audit -> headers -> limits -> host/origin -> auth -> router`.
  The resolution of the client's address comes before the audit, so that the record has the right one; the
  headers come before the limits, so that a 414 or a 431 has them too.

### 5. The proxy (E6.2)

* **No daemon beyond the loopback without a login.** `auth.mode = none` with a `server.listen` that is not
  `127.0.0.0/8`, `::1` or `localhost` is an error of the configuration, found when it loads, not at the first
  request. A `password` mode on a non-loopback address starts, with a warning in the log that the password
  and the cookie travel in clear (`auth.cookie_secure` has to be false there for a browser to keep it).
* **`server.trust_forwarded_for`** (false): when true, and only when the TCP peer is the loopback, the
  client's address is the **last** entry of `X-Forwarded-For` (the one the trusted proxy appended; the first
  can be written by the client) if it is an IP literal; otherwise the peer's. It is used for the brute-force
  key and the audit.
* **What the proxy has to do** is written in `deploy/README.md` with examples for nginx and Caddy: terminate
  TLS, keep `Host`, pass `X-Forwarded-For`, upgrade `/api/v1/telemetry` for WebSocket with a read timeout longer
  than the session's idle time, add HSTS. What the daemon owes it is tested.
* **In-process TLS stays out** (ADR-0006).

### 6. Audit (E6.4)

* One line of JSON per event, in a file (`audit.path`, empty is off) opened `O_APPEND`, created with mode
  0600 (a symbolic link in its place is refused), with a sequence number (which starts at 1 each time the
  daemon starts) and a UTC time. `audit.requests` is `changes` (default: what is not GET or HEAD, and every
  refusal: 401, 403, 413, 414, 415, 429, 431) or `all`. A command is always audited. What is kept of a
  request is its address, method, path without the query, status, user and duration, and never its body,
  headers or query; whatever a client sent is written as ASCII escapes, so it cannot end the line.
* **It never makes a thread that serves wait.** `record()` takes a short mutex, appends to a queue bounded
  in entries (`audit.queue_entries`, 1024; an entry is a few hundred bytes at most, the path being cut at
  512) and returns. When the queue is full the event is dropped and counted; the next line written says
  how many were lost (`{"type":"gap","dropped":N}`). One writer thread drains the queue **without holding
  the mutex while it writes**.
* **Rotation by size**: `audit.max_bytes` (1 MiB) and `audit.keep` (4): `audit.log` -> `audit.log.1` and so
  on. A write that fails (no space, a path that went away) is counted, the file closed and opened again
  one second later (the writer tries once a second, not in a loop); the events of the batch that failed
  are owed to the next line that is written, as a `gap`, like the ones dropped. Nothing throws and nothing
  waits, and stopping the daemon does not wait for a disk that does not answer. A path that cannot be
  opened at the start stops the start.
* The commands are audited **by the one place that sends them** (the endpoint of section 8), with the user,
  the address, the id, the type and argument, and what happened, so that a line is complete. The hook of
  `CommandSender` stays for any other sender.
* The unit has `LogsDirectory=webhmi`, which stays writable under `ProtectSystem=strict`.

### 7. The units, and fuzzing (E6.3, E6.5)

* The three units get `SystemCallFilter=@system-service` with `SystemCallErrorNumber=EPERM` (a refused
  call fails; it does not kill the service), `RestrictNamespaces`, `ProtectClock`, `ProtectHostname`,
  `ProtectKernelLogs`, `ProtectProc=invisible`, `ProcSubset=pid`, `MemoryDenyWriteExecute`,
  `RestrictSUIDSGID`, `UMask=0077`, `DevicePolicy=closed`, `LogsDirectory` and `IPAddressDeny=any` with
  `IPAddressAllow=localhost`, because the default is the loopback (a drop-in adds the address of a proxy
  on another host). `PrivateDevices` and `PrivateUsers` are **not** set: the first gives the service a
  `/dev` of its own and the bridge is a file of the shared `/dev/shm`; the second changes who owns the
  files the daemon checks. The filter is checked against **what the daemon actually calls**: the syscalls
  of a run of the daemon with the simulator, a login, the front end, a WebSocket and an audit log, under
  `strace -f`, are all in `systemd-analyze syscall-filter @system-service` (46 calls). The CI step
  `scripts/verify-units.sh` runs `systemd-analyze security --offline` on each unit with a threshold of 2.0
  (they score 1.5; before this, 4.6), and `test_deploy_units` pins the directives. Starting the units under
  a real `systemd` is **not** done: the environment this is built in has none, and a CI job nobody can run
  beforehand is what fails first. It is for the hardware gate (E7.4).
* **Fuzz targets** (libFuzzer, ASan and UBSan; `tests/fuzz/`) for: the query and percent decoding, the
  router, the configuration, the client's WebSocket messages and UTF-8, the cookie, `X-Forwarded-For`,
  `Host`, `Origin` and `Content-Type` (through the guard), the credentials file and the hash string, the
  body of login (and, with M6-9, of the command), and **the whole chain with the router** driven by bytes
  (with or without the cookie of a live session, so that the requests that are let through are reached
  too). Each target holds the code to a **property**, not only to not crashing: a login opens for exactly
  one body, without a session nothing is served but the health check, every answer has the security
  headers, the guard lets through no `Origin: null` and no site that is not this one, an accepted
  configuration prints as one that is accepted again (`tests/fuzz/README.md` lists them). Each has a seed
  corpus in `tests/fuzz/corpus/<target>/`, where what a finding was is kept as a regression. A small
  program replays the corpus as an ordinary test (`fuzz_corpus_replay`) in every configuration, GCC, armv7
  under `qemu-user` and the sanitizers included, and a CI job fuzzes each target for a fixed number of runs
  with a fixed seed (a time limit would make the result depend on the machine). The HTTP parser and the
  WebSocket framing of cpp-httplib are a third party's and are not fuzzed here; that is written as a limit.
  A pass of 1.5 million runs per target found nothing, and the properties were checked by breaking the
  code they guard (the origin check, the loopback rule of `X-Forwarded-For`, the password check, the access
  table), which each target caught.

### 8. A command from the page (E6.6)

* **`POST /api/v1/commands`**, role `operator`: `{"type":"nop|set_mode|reset_counters","argument":N}`. The
  types are the reference set of the contract, as strings. `202 {"id":N}` when it is queued, 400
  `invalid_command` with the reason `validate_command` gives, 413, 415, 503 `queue_full` with
  `Retry-After: 1`, and 503 `rt_unavailable` when the RT side is not there or its data is stale: **a
  command is not queued for a process that is not running**, since it would be carried out whenever it comes
  back. What came of it is read from `/status` (`commands_applied`, `commands_rejected`) and from the audit.
  As built, the body is read strictly: a JSON object with `type` (a string) and, optionally, `argument`
  (a whole number: `1.0`, `"1"` and `true` are refused and nothing is guessed from them), and no other key.
  What the RT side accepts is decided by `bridge::validate_command`, the function it uses itself, and its
  reason goes into the 400. Every 503 carries `Retry-After: 1`, as the document says, whatever its reason.
  Nothing the endpoint answers is cached (`Cache-Control: no-store`).
* **`IBridgeCommander`** next to the reader, and the shared-memory reader implements it: one mutex around
  the sender, the same that guards the remapping, so that the sender is used by one thread at a time and
  never holds a pointer into a mapping that was replaced. The RT side never takes that mutex. The sender
  is single-producer, as the channel requires; if the RT process comes back as a new one (the mapping is
  made again) the sender is made again too and the ids go on from where they were, skipping 0.
* **Fresh data, not only a mapping**: `rt_is_current` is true when the reader is connected, has a status,
  and the status is no older than `bridge.stale_after_ms`; the same rule that `/status` uses to say `ok`.
* **Audit**: a command that reaches the checks is written as a `command` line (user, address, id, type,
  argument, and the result: `queued`, `queue_full`, `rt_unavailable` or `invalid`), whatever `audit.requests`
  says. `queued` is all the daemon can know: whether the RT side carried it out is in the counters of
  `/status`. A body that does not parse is only the `request` line, with its 400. A request that the
  role refuses (a `viewer` that sends a command, 403) is audited with the user that was refused, which
  is the one case in which a refusal knows who asked.
* The page has a control for `operator`s (the four modes and the counters, each with a confirmation to
  which the keyboard goes, not sent twice, and with what became of it said in words), a login form, and
  handles the end of the session (a 401 sends it to the form; the WebSocket's close code 1008 does the
  same, and so does what the page learns when it asks who it is, once a minute and when it is shown
  again). A `viewer` is shown the state and no controls. The controls are off while the RT side is not
  running, which is the daemon's rule shown, and not a second one.
* The WebSocket: an upgrade without a session is 401, with a wrong `Origin` or `Host` it is 403 (the chain
  does it); the connection is bound to the session, **the hub looks every second at whether its sessions
  are still valid** and closes the ones that are not with 1008 `session ended`, which also covers a logout.

## Consequences

* The API gains five routes, a cookie and a set of configuration keys (`auth.*`, `audit.*`,
  `server.allowed_hosts`, `server.trust_forwarded_for`), all of which are in the interfaces that M7 freezes;
  that is why they are closed here.
* The daemon is safe to leave on a LAN only with a proxy and a login, and the default configuration still
  is the loopback with no login and read-only. A deployment that needs commands without passwords (a proxy
  that authenticates) has to say so in `auth.anonymous_role`.
* Not done, and written as limits: TLS on the device, multi-factor, a way to change a password from the page
  (the file is managed with `webhmi-passwd` and a restart), a lock per user, sessions that survive a
  restart, HSTS from the daemon, reading the client's address from anything but `X-Forwarded-For`, a figure
  for the cost of the hash on a board (the iterations are calibrated by whoever has it), the real `systemd`
  starting the units, fuzzing the third-party HTTP parser.
* A login is the one request that keeps a thread for seconds on a slow core. Calibrating the iterations is
  part of installing it.
* Where an attack is only stopped by one layer (a rebinding page is stopped by the `Host` list and, in
  `password` mode, also by the cookie), both are kept.

## Alternatives considered

* **HTTP Basic with the hash checked on every request**: stateless and the smallest, but it costs a hash
  on each request (seconds on the board), the credentials travel on all of them, and a WebSocket from a
  browser cannot set the header. Rejected.
* **A bearer token in the page's memory**: it would not need CSRF defences, but a WebSocket cannot carry it
  (it needs a one-time ticket and one more endpoint) and a script can read it. The cookie is `HttpOnly`,
  the defences are four checks that are cheap to test, and the WebSocket needs nothing more.
* **OpenSSL or mbedTLS for the hash**: audited code, and the dependency of the TLS that D8 leaves out. The
  primitives are short, have published vectors and run under the CI on the target's architectures; if TLS
  comes in a later release, this can move to it.
* **scrypt or Argon2**: better against hardware attackers, but they need memory (tens of MiB, which the
  `minimal` profile does not have) or a library. PBKDF2 with a high count is what a small device can run.
* **A lock per user name after failures**: stops a guess against one account, and lets anyone lock the
  operator out. The key per address and the serial verification are the choice.
* **Commands left out of 1.0.0**: smaller, but then the roles, the CSRF defences and the audit of E6.4 would
  protect nothing that changes anything, and could not be tested against a real action. Asked of the project's
  owner and decided: they are in, as the last item of the milestone, so that they can be cut without blocking
  the rest.
