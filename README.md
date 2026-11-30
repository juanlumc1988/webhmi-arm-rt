# webhmi-arm-rt
Embedded web HMI for ARM Linux devices, served by a lightweight C++ server that coexists with real-time workloads. Configurable resource profiles, lock-free RT↔web bridge, PREEMPT_RT-aware, with unit tests and ARM cross-compilation.

**Status: design phase.** No code yet and no target hardware chosen.

- [`docs/initial-scope.md`](docs/initial-scope.md): original context and scope (architecture, resource profiles, RT-coexistence requirements, test strategy).
- [`docs/roadmap.md`](docs/roadmap.md): epics, milestones, open decisions, and how work is split into pull requests and milestone branches.

## Building

Needs CMake 3.20 or newer, a C++17 compiler and git. The first configure
downloads GoogleTest (pinned by tag and commit), so it needs network access;
see `cmake/WebhmiDependencies.cmake` for offline builds.

```console
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DWEBHMI_WERROR=ON
$ cmake --build build -j
$ ctest --test-dir build --output-on-failure
```

## License

Apache-2.0. See [LICENSE](LICENSE).
