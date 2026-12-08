# Architecture decision records

One short file per decision that shapes the code and would be expensive to
reverse. Copy [`template.md`](template.md), number it with the next free
`NNNN`, and keep the title specific. A decision is never edited away: a later one
supersedes it and both stay, with the status of the old one updated.

An ADR belongs in the same milestone branch as the change it justifies, and the
roadmap's "Decisions and ADRs" section of the milestone PR lists it.

| ADR | Title | Status |
|---|---|---|
| [0001](0001-cpp-standard-and-test-framework.md) | C++ standard and test framework | accepted |
| [0002](0002-rt-web-transport.md) | RT <-> web transport: shared-memory rings | accepted |
| [0003](0003-front-end-framework-and-size-budget.md) | Front end: Preact, Vite and TypeScript, within 50 KB | accepted |
| [0004](0004-front-end-delivery.md) | Front end delivery: files on the file system, read once at start | accepted |
| [0005](0005-http-server-library.md) | HTTP server library: cpp-httplib, with a thread per WebSocket connection to plan for | accepted |
| [0006](0006-scope-without-target-hardware.md) | Release 1.0.0 without a target board: what it claims and where the limits are written | accepted |
| [0007](0007-websocket-layer-and-telemetry-pump.md) | The WebSocket layer and the telemetry pump | accepted |
| [0008](0008-authentication-sessions-and-commands.md) | Authentication, sessions, hardening and the command endpoint | accepted |
| [0009](0009-versions-freeze-packages-and-release.md) | Release 1.0.0: the versions, the freeze of the interfaces, the packages, the licences and the release | accepted |
