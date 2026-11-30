# ADR-0001: C++ standard and test framework

- Status: accepted
- Date: 2026-11-30
- Decides: D2 and D3 of [`docs/roadmap.md`](../roadmap.md)

## Context

The project targets ARM Linux devices whose toolchain is chosen by the BSP, so
the C++ standard has to be a deliberate decision rather than whatever the host
compiler defaults to. Some of the code (the RT↔web bridge, §4.2 of the scope
document) is shared between a real-time process and the web process, and may
have to build with the oldest compiler a BSP ships. The rest is a normal
application.

Tests are a first-class requirement (§10 of the scope document): unit tests on
host, the same tests on ARM under `qemu-user`, sanitizers, and fakes for the
HTTP server and the RT side.

## Decision

**C++ standard**

- The application and its tests are **C++17** (`CXX_STANDARD 17`, extensions
  off).
- Headers and sources under `bridge/` (data contract, SPSC ring, snapshot) are
  written in **C++11**. From E1.1 a compile-only target builds them with
  `-std=c++11` so the constraint is checked rather than remembered.
- The standard is chosen per target through `webhmi_configure(<target> <std>)`
  in the root `CMakeLists.txt`.

**Test framework**

- **GoogleTest and GoogleMock**, fetched with `FetchContent` and pinned twice,
  by tag and by commit (`cmake/WebhmiDependencies.cmake`): currently `v1.17.0`.
  A tag that moves upstream fails the configure.
- GoogleMock is built because hand-written fakes for `IHttpServer` and the RT
  side are the main test device, and mocks make interaction tests short.
- One `ctest` entry per test binary, registered with `add_test()`, not
  `gtest_discover_tests()`: discovery runs the binary at build time, which a
  cross build can only do through an emulator.

## Consequences

- A C++17 compiler is required. Roughly GCC 8 / Clang 7 or newer; this is **not
  verified against any BSP** yet. CI uses the compilers of its Ubuntu runner and
  therefore proves nothing about older ones. Once D6 and D9 identify the BSP's
  compiler, add a job that builds with exactly that version.
- GoogleTest 1.17 requires C++17, which the test targets satisfy. Tests of
  `bridge/` are built as C++17 and link GoogleTest; only the compile-only
  header check uses C++11.
- First configure needs network access to GitHub. Offline builds use
  `-DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=<path>`; a git checkout supplied that
  way is still verified against the pinned commit.
- `nlohmann/json` (D4) is C++11, so it fits either standard.

## Alternatives considered

- **C++14 everywhere.** Widest compiler reach, but gives up `std::optional`,
  `std::string_view` and structured bindings in code that has no reason to avoid
  them, and GoogleTest 1.17 would not build. The code that does need the
  widest reach is exactly `bridge/`, handled above.
- **C++20.** Not worth the risk of an older BSP compiler for what it adds here.
- **doctest, vendored.** Used by `rewind-mcu` and `bitwise-bus`: a single header,
  no network at configure time. It has no mocking, which would mean writing
  that part by hand. Revisit if the offline-build requirement turns out to be
  strict.
