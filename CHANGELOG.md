# Changelog

All notable changes to this project are written here, by version. The format is that of
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the versions follow
[Semantic Versioning](https://semver.org/) as [ADR-0009](docs/adr/0009-versions-freeze-packages-and-release.md)
defines it: one version for the product, and one for each of its four interfaces. What each interface
looked like in each release is frozen in [`docs/interfaces.lock.json`](docs/interfaces.lock.json), and a
test fails when a document changes and its version does not.

The notes of a release are this section of the version, followed by
[`docs/release-limits.md`](docs/release-limits.md): what the release was and was not tested on.

## [1.0.0] - 2026-12-08

The first release. **It was built and tested on x86-64 and, under `qemu-user`, on armv7 and aarch64. It
was not run on a board**, and it does not claim that the web side leaves a real-time deadline alone:
that is designed for and has a harness and a procedure, and is not measured
([`docs/release-limits.md`](docs/release-limits.md), [`docs/hardware-validation.md`](docs/hardware-validation.md)).

### Interfaces, frozen at this release

| Interface | Version | Where |
|---|---|---|
| HTTP API | 1.0.0 | `/api/v1`, [`docs/api/openapi.json`](docs/api/openapi.json) |
| WebSocket protocol | 1.0.0 | `GET /api/v1/telemetry`, `"v":1`, [`docs/api/telemetry-websocket.json`](docs/api/telemetry-websocket.json) |
| Configuration | 1.0.0 | [`docs/config/webhmi-config.schema.json`](docs/config/webhmi-config.schema.json) |
| Bridge contract | 1.0 | [`include/webhmi/bridge/contract.h`](include/webhmi/bridge/contract.h) |

### Added

- **The bridge** between a real-time process and the web side, in shared memory and in C++11: a
  wait-free SPSC ring for events, a seqlock and a triple buffer for latest-value data, and a command
  channel that validates on both sides and rejects, never blocks, when full. `webhmi-rt-sim` stands in
  for the real-time process.
- **`webhmid`**, the web side: reads the bridge, serves the API and the front end over HTTP, starts
  without the real-time process and follows it when it goes away and comes back. The API:
  `GET /api/v1/health`, `/version`, `/status`, `/auth/session`, `POST /auth/login`, `/auth/logout`,
  `/commands`.
- **The front end**, in Preact and within 50 KB, served as files from `/usr/share/webhmi/web`.
- **Live telemetry**: a WebSocket that pushes the latest value of each signal at a bounded rate, with
  a layer that never lets a slow client delay another or the real-time side.
- **Resource profiles** (`dedicated`, `shared`, `minimal`) that the daemon applies to its own process
  (CPU affinity, scheduling, `nice`, limits), and a systemd unit for each.
- **Security**: a login with roles `viewer` and `operator` (`auth.mode` `password`; PBKDF2-HMAC-SHA256,
  `webhmi-passwd`), sessions in a cookie, the `Host`, `Origin` and content-type checks, security headers
  and a Content-Security-Policy with no inline script, an audit log that never makes a request wait,
  hardened units scored by `systemd-analyze security`, and fuzz targets with a corpus. **No TLS in the
  daemon**: behind a proxy that ends it, for anything but the loopback.
- **Commands from the page**: `nop`, `set_mode` and `reset_counters`, for an `operator`, audited.
- **Packages**: a `.tar.gz` and a `.deb` for armv7 and aarch64 (the daemon, `webhmi-passwd`, the units,
  the example configuration, the front end, the documents and the licences), `cmake --install` rules,
  and the inventory of third-party licences (`licenses/`).
- **The validation harness** of the real-time property (`tests/rt/`, `webhmi-rt-eval`, `webhmi-ws-load`)
  and the procedure to run it on a board. Run from a checkout: not in the packages.

### Notes

- The configuration file has no version of its own. A key that a later `1.x` adds is optional.
- Sessions do not survive a restart. The password of a user changes with `webhmi-passwd` and a restart.
- This tag is the first that the release workflow publishes. Its runs on a pull request and by hand make
  the same packages, checksums and notes and publish nothing: the step that creates the release is the
  only one that a tag alone exercises.

[1.0.0]: https://github.com/juanlumc1988/webhmi-arm-rt/releases/tag/v1.0.0
