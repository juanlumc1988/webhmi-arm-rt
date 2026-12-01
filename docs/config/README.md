# Configuration

The web side (`webhmid`) is configured by a JSON file laid over a **resource
profile**. The profile says what the daemon does by default on a machine of a given
kind; the file says where this machine differs. Nothing else supplies a value, and
nothing has a default of its own in code.

| Profile | When | What the web side does |
|---|---|---|
| `dedicated` | cores to spare, the real-time side isolated | 4 threads, 64 connections, 50 Hz telemetry, normal priority |
| `shared` (default) | the real-time side is present, resources medium | 2 threads, 16 connections, 10 Hz, `nice` 10 |
| `minimal` | a demanding real-time side, little CPU and RAM | 1 thread, 4 connections, 2 Hz, `nice` 19, `SCHED_BATCH` |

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
pointed at [the schema](webhmi-config.schema.json).

## What is refused

The file is read as strict JSON and a mistake is an error, never a guess, and all
the errors are reported at once, each with the key and what is allowed there:

* no comments, no trailing commas, no `null`;
* a key twice in one object;
* a key that is not known (`"thread": 4` does not quietly leave `threads` alone);
* a value of the wrong type, or a number that is not a whole number or is out of range;
* settings that contradict each other: `threads` or `telemetry.max_websockets`
  above `server.max_connections`, a CPU listed twice, a memory limit under 8 MiB;
* a priority above normal (`nice` is 0 to 19) or a real-time scheduling policy:
  the web side must never compete with the real-time one.

The schema describes what a schema can say; the program's own validation is
authoritative and also checks the constraints between settings.

## Where it is applied

`webhmid` does not read this file yet: the configuration is the pure core (E3.1, E3.2).
Reading the file, and applying affinity, priority and the limits to the process, are
E3.3 and E3.4 (roadmap).
