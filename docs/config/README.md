# Configuration

The web side (`webhmid`) is configured by a JSON file laid over a **resource
profile**. The profile says what the daemon does by default on a machine of a given
kind; the file says where this machine differs. Nothing else supplies a value, and
nothing has a default of its own in code.

| Profile | When | What the web side does |
|---|---|---|
| `dedicated` | cores to spare, the real-time side isolated | 4 threads, 64 connections, 50 Hz telemetry to 16 clients (a slow one is dropped from the stream, not disconnected), normal priority |
| `shared` (default) | the real-time side is present, resources medium | 2 threads, 16 connections, 10 Hz to 4 clients (a slow one is disconnected after 5 s), `nice` 10 |
| `minimal` | a demanding real-time side, little CPU and RAM | 1 thread, 4 connections, 2 Hz to 1 client (disconnected after 3 s if slow), `nice` 19, `SCHED_BATCH` |

The figures are where to start, not measurements; they are to be tuned on the real
hardware with the real real-time load (roadmap E7). `cpu_affinity` is empty in all of
them: which cores belong to the web side depends on the board.

## A file

```json
{
  "$schema": "https://raw.githubusercontent.com/juanlumc1988/webhmi-arm-rt/main/docs/config/webhmi-config.schema.json",
  "profile": "minimal",
  "server": { "port": 9090 },
  "resources": { "cpu_affinity": [2, 3] },
  "frontend": { "static_dir": "/usr/share/webhmi/web" }
}
```

Every key is optional. `profile` names the profile (`shared` if absent) and an object
given for a section changes **only the keys it contains**: the file above is `minimal`
with the port, the CPUs and the front end changed. A list (`cpu_affinity`) replaces the
profile's list as a whole. `"$schema"` is accepted and ignored: it is how an editor is
pointed at [the schema](webhmi-config.schema.json). The schema has a version (its top-level `version`,
three numbers): a key that a later release adds is optional and is a minor, one that goes or changes its
meaning is a major ([ADR-0009](../adr/0009-versions-freeze-packages-and-release.md)). The file has none.

## Whom the server answers (`server.allowed_hosts`, `server.trust_forwarded_for`)

* `allowed_hosts`: the names a request's `Host` may have, in lower case and without a port; a request
  with another is refused with 403 whatever the authentication, which is what stops a page of another
  site from reaching the server by pointing its own name at the device (DNS rebinding). Empty means
  `localhost`, `127.0.0.1` and `::1`, and it is **required** when `listen` is not the loopback: the
  names the clients type, or the ones the proxy forwards.
* `trust_forwarded_for` (default off): behind a proxy on this machine every connection comes from the
  loopback, and the login throttle and the audit would take all the clients for one. With this on, and
  only for a connection from the loopback, the client is the **last** entry of `X-Forwarded-For`, the
  one the proxy appended (the first can be written by the client), if it is an IP address.
* `auth.mode: "none"` is refused unless `listen` is the loopback (`localhost`, `127.0.0.0/8`, `::1`): a
  server open to the network that asks nobody is a mistake to catch when the file is read, not at the
  first request.

## Who may ask (`auth`)

Designed in [ADR-0008](../adr/0008-authentication-sessions-and-commands.md).

* `mode: "none"` (every profile): nobody is asked. A request is anonymous and may do what
  `anonymous_role` says: `viewer` reads, `operator` also sends commands (for a daemon behind a proxy that
  does the authentication; by default nothing that changes anything is allowed). It needs a
  loopback listener.
* `mode: "password"`: a login with the users of `credentials_file`, which `webhmi-passwd` makes:

  ```console
  $ webhmi-passwd --user ana --role operator --calibrate 800 >> /etc/webhmi/users
  $ chmod 600 /etc/webhmi/users
  ```

  The file is refused unless it belongs to the user the daemon runs as (or root) and is closed to
  the group and others. It is read at start: a change needs a restart. `--calibrate` picks the iterations
  of the password hash that take that many milliseconds on this machine (the default is 600 000, which
  takes seconds on a small core); a login keeps a thread that long, and only one login is computed at a
  time.
* `session_idle_s` / `session_max_s`: a session ends after that long without use / since the login.
  `max_sessions` bounds the table; when it is full, the one used least recently ends. Sessions are in
  memory: a restart logs everybody out.
* `cookie_secure` (true): the session cookie is sent over HTTPS only, which is what a browser speaks
  to the proxy; set it to false only for a daemon reached over plain HTTP.
* `allowed_origins`: besides the one the request's `Host` names, the origins that may send a request
  that changes something or open the WebSocket (`https://hmi.example.net`). Written as a browser
  sends it, because that is how it is compared: lower case, no path, and no port that is the
  default of the scheme (`:80` for `http`, `:443` for `https`), which a browser leaves out. One
  written otherwise could never match and is refused.

## What is kept of who asked (`audit`)

Designed in [ADR-0008](../adr/0008-authentication-sessions-and-commands.md), section 6.

* `path` (empty in every profile: no record): an absolute path. The daemon appends one JSON object per
  line, with a sequence number and a UTC time, to a file that it opens at start (it creates it with
  mode 0600; an existing one keeps its own): a path it cannot write stops the start, so that a record that was asked for is not quietly missing. A symbolic
  link in its place is refused. With the units of `deploy/` the place is `/var/log/webhmi/audit.log`.
* `requests`: `changes` (what is not a GET or a HEAD, and every refusal) or `all`. What is kept of a
  request is its address, method, path (without the query), status, user and duration: never the body,
  the headers or the query. A command is kept whatever this says.
* `max_bytes`, `keep`: the file is moved aside when a write would take it past `max_bytes`
  (`audit.log` becomes `audit.log.1`, that one `.2`, and the one past `keep` is removed).
* `queue_entries`: the events that may wait for the disk. **No request waits for the record**: when the
  queue is full the event is dropped and counted, and the next line written is
  `{"type":"gap","dropped":N}`, so that a hole is visible. The same line reports what could not be written
  because the disk refused it. The `seq` of the lines also shows a hole.

## What is refused

The file is read as strict JSON and a mistake is an error, never a guess. The errors are
reported together, each with the key and what is allowed there, in two rounds. The second
waits for the first, because it is judged on the values that were read.

**Reading the file** (all of these are reported together):

* no comments, no trailing commas, no `null`;
* a key twice in one object;
* a key that is not known (`"thread": 4` does not quietly leave `threads` alone);
* a value of the wrong type, or a number that is not a whole number or does not fit its field;
* a word that is not one of those allowed (`scheduler` is `other`, `batch` or `idle`: a real-time
  policy is not offered, the web side must never compete with the real-time one; `log.level`).

**What was read** (once the file reads, all of these are reported together):

* a number outside the range of its setting (`nice` is 0 to 19, for one: never above normal
  priority);
* settings that contradict each other: `threads` or `telemetry.max_websockets` above
  `server.max_connections`, a CPU listed twice, a memory limit too small for the stacks of the
  threads (8 MiB each: `(threads + max_websockets + 3) × 8 + 8` MiB at least: the serving
  threads, one for each WebSocket connection admitted, the listening thread, the telemetry pump and
  the main one).

The schema describes what a schema can say; the program's own validation is authoritative and
also checks the constraints between settings.

## Where it is applied

`webhmid --config FILE` reads the file (at most 64 KiB, once, at start), lays it over the profile
(`--profile NAME` wins over the file's own) and then each option of the command line over that
(`--port`, `--threads`, `--listen`, `--region`, `--stale-ms`, `--static-dir`, `--auth`). The result
is validated as a whole, since an option can contradict what it is laid over, and
`--print-config` prints it as JSON and exits, which is also a file that can be read back.

What it asks of the process is put into effect **before the daemon creates anything**, in this
order, and the first that cannot be put into effect stops the start (exit 1, nothing listens): a
daemon that was asked to leave the real-time side its CPUs and could not does not run as if it
had.

| Step | Setting | How | Note |
|---|---|---|---|
| 1 | open files | `RLIMIT_NOFILE` = `max_connections` + 64 | the second line behind the server's own cap on connections |
| 2 | memory | `RLIMIT_DATA` = `memory_limit_bytes` | only if set; counts the stacks of the threads, hence the floor above |
| 3 | thread stacks | `pthread_setattr_default_np` = 8 MiB | always, for every thread made afterwards: the size the floor above is made of, and not the `ulimit -s` the process came with (glibc takes that one when the process starts) |
| 4 | CPUs | `sched_setaffinity`, read back | only if `cpu_affinity` is not empty; a CPU that is not there is an error, not a partial application |
| 5 | policy | `sched_setscheduler` | `other`, `batch` or `idle`; never real-time |
| 6 | niceness | `setpriority` | never below the current one |

Limits are lowered, never raised past the hard limit the service manager gave (`LimitNOFILE=`,
`MemoryMax=`). The restrictions on what is taken come first and the changes of priority last, so a
failure part way leaves the process restricted and not promoted. The stack size, the CPUs, the policy
and the niceness belong to the thread that sets them, or are the default of the ones made afterwards,
and are inherited by the ones it creates later, which is why this is done before the server starts its
threads; the tests read them from `/proc/<pid>/task/*` to prove it. If the system will not give the
server its threads (a limit on memory or on tasks), `webhmid` stops with exit status 1 and says
`cannot create the N serving threads`, and does not abort. The thread stacks need glibc: on another C
library the step fails, and so does the start, which says why.

`server.listen`, `port`, `threads`, `max_connections`, the three timeouts and `max_body_bytes` reach
the server (at most `max_connections` connections are held at once; the next is closed).
`telemetry.rate_hz`, `max_websockets`, `slow_client` and `slow_client_ms` reach the telemetry
(docs/adr/0007): a pump that sends at most `rate_hz` messages a second to the clients of
`GET /api/v1/telemetry` (a WebSocket), at most `max_websockets` of them at once. With either at 0
there is no endpoint and no pump.
