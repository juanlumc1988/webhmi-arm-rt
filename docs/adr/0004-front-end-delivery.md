# ADR-0004: Front end delivery: files on the file system, read once at start

- Status: accepted
- Date: 2026-12-01

## Context

The built front end (ADR-0003) has to reach the browser from the daemon. The roadmap
(E8.4) asked whether to **embed it in the binary** or **serve it from the file
system**, and to precompress it either way.

What is already decided bears on it. `webhmi::http::StaticSite` holds the files of the
front end in a table in memory, built when the daemon starts, and serves from that
table: a request's path is only ever a key into it, nothing a client sends reaches
the file system, and nothing is read from disk while serving. A file and its `.gz` are
one entry with two forms, chosen by `Accept-Encoding`. Embedding and serving from the
file system therefore differ in one thing only: where the table is filled from, a
directory (`StaticSite::load_directory`) or an array compiled into the program
(`StaticSite::add`, the same call).

The measurements of the current build (`npm run package`, Vite 7, Preact 10):

| | bytes |
|---|---|
| the files (HTML, JavaScript, CSS) | 25,858 |
| their `.gz` (level 9) | 10,187 |
| held in the daemon's memory, both forms | 36,045 |
| the initial load a browser receives (gzip) | about 10 KB, of the 50 KB budget |

## Decision

**The front end is a directory of files, given with `--static-dir` and read once at
start.** `npm run package` builds it and writes the `.gz` beside each text file
(`web/scripts/precompress.mjs`: best level, no time or name in the header so that
the same input is the same bytes, read back to check it unzips to the file, not
written where it would not be smaller). Embedding in the binary is not done.

## Consequences

- The C++ build does not depend on the front end build: no Node, no generated source,
  no step that has to run before the daemon compiles, and a cross build for ARM needs
  nothing it did not need. The front end can be rebuilt, changed or replaced without
  recompiling the daemon, and the other way round.
- It costs a directory to deploy and keep consistent with the daemon. The front end
  checks the API version it speaks (`api` must be `v1`) and refuses a daemon that
  answers otherwise, so a mismatch is a message and not a broken page.
- The daemon fails to start, and says why, if the directory is missing, empty, over its
  limits (4096 files, 4 MiB a file, 32 MiB in all) or unreadable, rather than running
  with half a front end; the files are read once, so replacing them under a running
  daemon is not seen until it is restarted. A snapshot is also what keeps one release
  consistent, with its ETags.
- The memory is the size of the front end, both forms (36 KB today), and no file-system
  or compression work is done while serving, which is what a daemon that shares a
  machine with a real-time process wants.
- Where the directory lives on the device (for example `/usr/share/webhmi/web`) and
  how it is installed are packaging (E9). If packaging wants **one file** (to sign it,
  or to update it atomically), embedding is a small tool that emits the `add()` calls
  from `dist/`, run when the image is built, and the daemon does not change; that is
  an extension of this decision, not a reversal of it.

## Alternatives considered

**Embed in the binary** (a generated source, `ld -b binary` or `.incbin`). One file to
deploy and nothing to go missing at run time. Not chosen because it ties the daemon's
build to the front end's (Node in the C++ pipeline, or a generated file that has to be
kept in step by hand), because every change to a front end that is meant to change often
rebuilds and re-releases the daemon, and because it solves a deployment problem that
does not exist yet. The design keeps the option open at no cost.

**Serve straight from the disk on each request** (cpp-httplib's mount, or reading the
file per request). Rejected before this: it puts the file system within reach of the
request path (path traversal becomes something to get right), does work on the serving
threads that share a machine with real-time ones, and the library's mount is not thread
safe.

**Compress on the fly.** Spends the board's CPU on every request for what can be done once
at build time, and needs a compression library in the daemon; the build already does it
better (level 9) and once.
