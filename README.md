# webhmi-arm-rt
Embedded web HMI for ARM Linux devices, served by a lightweight C++ server that coexists with real-time workloads. Configurable resource profiles, lock-free RT↔web bridge, PREEMPT_RT-aware, with unit tests and ARM cross-compilation.

**Status: early.** The RT↔web bridge exists and is tested; there is no web server yet
and no target hardware chosen.

- [`docs/initial-scope.md`](docs/initial-scope.md): original context and scope (architecture, resource profiles, RT-coexistence requirements, test strategy).
- [`docs/roadmap.md`](docs/roadmap.md): epics, milestones, open decisions, and how work is split into pull requests and milestone branches.

## What exists

- **The bridge** (`include/webhmi/bridge/`, C++11): the data contract and a
  versioned shared-memory region; a wait-free SPSC ring for events, a seqlock
  and a triple buffer for latest-value data; and a command channel that
  validates on both sides. See [docs/adr/0002](docs/adr/0002-rt-web-transport.md)
  for why shared memory and not a socket.
- **`webhmi-rt-sim`** (`tools/rt_sim/`): stands in for the real-time process,
  following the same rules (fixed work per cycle, no allocation, bounded
  command intake) and reporting what its own calls into the bridge cost.
  `webhmi-rt-sim --help`.
- **`webhmi-bench-transport`** (`tools/bench_transport/`): the measurement behind
  ADR-0002.

## Building

Needs CMake 3.20 or newer, a C++17 compiler and git. The first configure
downloads GoogleTest (pinned by tag and commit), so it needs network access;
see `cmake/WebhmiDependencies.cmake` for offline builds.

```console
$ cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Debug -DWEBHMI_WERROR=ON
$ cmake --build build -j
$ ctest --test-dir build --output-on-failure
```

### Cross-compiling for ARM

On a Debian/Ubuntu host, with `g++-arm-linux-gnueabihf` (32-bit, the primary
target), `g++-aarch64-linux-gnu` and `qemu-user` installed:

```console
$ cmake -S . -B build-armv7 -G Ninja \
        -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/arm-linux-gnueabihf.cmake
$ cmake --build build-armv7 -j
$ ctest --test-dir build-armv7 --output-on-failure   # runs under qemu-arm
```

`cmake/toolchains/aarch64-linux-gnu.cmake` does the same for 64-bit ARM. The
emulator is picked up automatically when `qemu-arm` / `qemu-aarch64` is on the
`PATH`; pass your own `-DCMAKE_CROSSCOMPILING_EMULATOR="qemu-arm;-L;<sysroot>;-cpu;cortex-a9"`
to emulate a specific core. Without an emulator the tests are built but `ctest`
fails, on purpose. QEMU user-mode emulation checks that the code builds and
runs on ARM; it does not reproduce real memory reordering or timing, so it does
not replace testing on the target.

## Static checks

`scripts/lint.sh` runs clang-format, clang-tidy and cppcheck over the C++
sources, and CI runs the same script. `scripts/lint.sh --fix` applies
clang-format in place first. Needs `clang`, `clang-format`, `clang-tidy`,
`cppcheck` and `ninja`; CI uses the versions of Ubuntu 24.04 (LLVM 18,
cppcheck 2.13), and other versions can report different findings. The checks
are blocking: `.clang-tidy` treats every warning as an error.

## License

Apache-2.0. See [LICENSE](LICENSE).
