<!--
SPDX-License-Identifier: Apache-2.0
Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with real-time workloads.
-->

# Third-party licences

webhmi-arm-rt is Apache-2.0 ([`LICENSE`](../LICENSE)). This directory is what it holds that is not its
own, and it goes in every package (`/usr/share/doc/webhmi/licenses`).

## In the packages

| Component | Version | Licence | Where it is | Text |
|---|---|---|---|---|
| cpp-httplib | 0.69.0 | MIT | compiled into `webhmid`: the HTTP server | [`cpp-httplib.LICENSE`](cpp-httplib.LICENSE) |
| nlohmann/json | 3.12.0 | MIT | compiled into `webhmid`: the JSON of the API and of the configuration | [`nlohmann-json.LICENSE.MIT`](nlohmann-json.LICENSE.MIT) |
| Preact | 10.29.8 | MIT | bundled into the front end (`/usr/share/webhmi/web`) | [`preact.LICENSE`](preact.LICENSE) |
| Vite | 7.3.8 | MIT | the module-preload helper that the bundler writes into the front end's script | [`vite.LICENSE`](vite.LICENSE) (its own licence, without the list of what Vite bundles into itself) |

Each of these is MIT: it asks that its notice goes with the copies, which is what this directory is.
The programs link the C library, libstdc++ and libgcc dynamically: those are the board's and are not in the
packages.

## Not in the packages

[`inventory.json`](inventory.json) lists every dependency that is fetched, with its version, licence and
what it is for: GoogleTest (BSD-3-Clause, the tests), the front end's build and test tools (npm), and
**Mongoose (GPL-2.0-only or commercial), which is fetched only with `-DWEBHMI_WITH_MONGOOSE=ON` to measure
the server it was compared with** ([ADR-0005](../docs/adr/0005-http-server-library.md)). A build that links
Mongoose cannot be distributed under Apache-2.0: its install step fails, and no package is made from it.

## How this is kept true

`tests/unit/test_licences.cpp` fails when a dependency is fetched and not in the inventory, when a pin or a
version differs, when the licence of the lockfile is another, when the text here is not the text of the
source that is fetched, when something that is not shipped has a text here or something shipped has none, and
when a file of this directory is not in the list of what a package holds. `npm run check-licences` (in `web/`)
does the same for the texts of what the front end bundles, against `node_modules`.
