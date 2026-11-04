# webhmi-arm-rt
Embedded web HMI for ARM Linux devices, served by a lightweight C++ server that coexists with real-time workloads. Configurable resource profiles, lock-free RT↔web bridge, PREEMPT_RT-aware, with unit tests and ARM cross-compilation.

**Status: design phase.** No code yet and no target hardware chosen. The
design documents are written in Spanish.

- [`docs/initial-scope.md`](docs/initial-scope.md): original context and scope (architecture, resource profiles, RT-coexistence requirements, test strategy).
- [`docs/roadmap.md`](docs/roadmap.md): epics, milestones, open decisions and how each epic is split into pull requests.

## License

Apache-2.0. See [LICENSE](LICENSE).
