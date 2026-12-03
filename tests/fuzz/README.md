<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# Fuzzing

What is exposed to a network is what reads bytes somebody else chose: the path and query of a
request, its headers, its body, the messages of a WebSocket client, and (at start) the files an
administrator edited. Each of those has a fuzz target, and one drives the **whole chain with the
router**. Designed in [ADR-0008](../../docs/adr/0008-authentication-sessions-and-commands.md), section 7.

| Target | Reads | Properties it holds the code to |
|---|---|---|
| `decode` | percent-decoding, the query | a decoding is never longer than its input |
| `router` | method and path, routes with `{param}` | answers 200/400/404/405 only; a parameter is non-empty; a 405 has `Allow` |
| `config` | the configuration file, with a profile | accepted means `validate()` finds nothing, and `to_json()` is accepted again as the same configuration |
| `ws_message` | the text of a WebSocket client's message | UTF-8 is checked first; the answer is JSON that is UTF-8 |
| `headers` | `Cookie`, `X-Forwarded-For`, and `Host`, `Origin`, `Content-Type`, `Upgrade` through the guard | a cookie is a piece of the header; a client address is believed only from the loopback and is an IP; what the guard lets through names this server and, if it can change something, came from it |
| `credentials` | the credentials file and a hash string | what is accepted prints and is accepted again; an error says why |
| `login` | the body of `POST /api/v1/auth/login` | a session is made for exactly one body: the user and password that exist |
| `chain` | a whole request (method, path, query, headers, body) with or without a live session | every answer has the security headers; without a session nothing is served but the health check (and a right login) |
| `command` | the body of `POST /api/v1/commands`, over an RT side that is up | 202, 400 or (over 256 bytes) 413; a command is queued exactly when the answer is 202, and it is one `validate_command` accepts |

## Two ways to run them

**As a test, always.** `webhmi-fuzz-replay` runs every target over `corpus/<target>/` and is the
ctest `fuzz_corpus_replay`, in every configuration the CI has: GCC and Clang, armv7 and aarch64 under
`qemu-user`, and with ASan/UBSan. It needs no libFuzzer, so what a fuzzing run once found stays found
everywhere. A target with no corpus fails.

**As a fuzzer.** libFuzzer, with ASan and UBSan, Clang only:

```console
$ CC=clang CXX=clang++ cmake -S . -B build-fuzz -G Ninja -DWEBHMI_FUZZ=ON \
      -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,fuzzer-no-link -fno-omit-frame-pointer -fno-sanitize-recover=all"
$ cmake --build build-fuzz -j --target webhmi-fuzz-chain      # or all of webhmi-fuzz-*
$ scripts/fuzz.sh --runs 20000 --seed 1                       # what CI runs
$ scripts/fuzz.sh --runs 20000000 --only chain --only headers # a long local pass
```

CI runs a fixed number of runs with a fixed seed, from a copy of the seed corpus: a time limit would
make what is covered depend on the runner. It is a check that the targets run and the seeds hold, not
a search: the search is the long local pass, and the corpus it grows is not committed (only what was
a finding, below).

## When a target finds something

The input is left in `build-fuzz/fuzz-artifacts/<target>/`. Reproduce it with the replay program
or the target itself (`webhmi-fuzz-<target> <file>`), fix the code, and **commit the file** to
`corpus/<target>/` under a name that says what it was (`pct-nul-in-param`, not `crash-3f2a…`). The test
then keeps it from coming back. A property that is wrong is fixed in `targets/<target>.cpp` with a
comment that says why.

## The seed corpus

`make_seeds.py` writes the seeds (`python3 tests/fuzz/make_seeds.py`): the structured ones are
built with the same cutting of bytes the targets use (`fuzz_input.h`: a string is a length byte and
then that many bytes). Findings are added by hand and not to the script.

## What this does not cover

* **The HTTP parser of cpp-httplib** is a third party's and is not fuzzed here: the targets start from
  a request already parsed. Its own tests and fuzzing are upstream's, and the daemon's limits on the
  request line and the headers (`limit_requests`, the library's own) are what stand in front of it.
  It is written as a limit in the roadmap.
* **The WebSocket framing** of the same library, for the same reason: `ws_message` starts from the text of
  a message that was already unframed.
* **Timing, concurrency and the disk** (the sessions, the throttle, the audit log under load) are
  tested by the unit tests and ThreadSanitizer, not by these targets, which are single-threaded and make
  a fresh state for every input so that a finding reproduces from its file alone.
