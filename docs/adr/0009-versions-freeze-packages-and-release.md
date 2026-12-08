# ADR-0009: Release 1.0.0: the versions, the freeze of the interfaces, the packages, the licences and the release

- Status: accepted
- Date: 2026-12-08

## Context

M7 is the release. [ADR-0006](0006-scope-without-target-hardware.md) says what `1.0.0` means: the
interfaces are versioned and frozen, there are installable artifacts for armv7 and aarch64, and the
limits are written. The roadmap (E9) lists four items; four things in them need a decision before any code:

* **"One source of the version in the binary, the API, the OpenAPI document, the WebSocket protocol,
  the configuration schema and the bridge contract" (E9.2).** The five are not one kind of number.
  The program's version is a property of a build. The bridge's is read by **two programs built apart**
  (the web side and the real-time side, which may be built years later with another toolchain) to decide
  whether they can talk, so it must change only when the layout does, and not with every release of the
  web side. The WebSocket protocol's is an integer on the wire (`"v":1`). Forcing all of them to be
  the CMake version would make a bug fix of the web side look like a change of the layout.
* **"A change to an interface without a version bump fails" (E9.2).** Something has to remember what an
  interface was when it was released, with no network, no history of git and no tool that an ARM
  runner under `qemu-user` does not have.
* **Packages (E9.1).** What is installed where, what a package may contain, and what the tools do with
  absolute paths: a file installed in `/etc` from a project whose prefix is `/usr` is *silently left
  out of a CPack tarball* unless `CPACK_SET_DESTDIR` is on (tried, with CMake 3.28: the `.deb` had it and
  the `.tar.gz` did not). A package that is wrong this way passes any test that looks at the build tree,
  so what the tests look at is the package.
* **Licences (E9.3)** matter because of D1: the daemon's binary has cpp-httplib and nlohmann/json
  inside (both MIT: the notice must travel with the binary), and the front end has Preact. Mongoose,
  GPL-2.0-only or commercial, is fetched only for the comparison of the server spike and must never be
  in anything that is distributed.
* **The release (E9.4)** can be done by hand or by a workflow. A new workflow file cannot be started
  by hand from a branch until it is on the default branch, so "exercise it without publishing" has to be
  built into the workflow.

## Decision

### 1. One product version

The product's version is the CMake `project(VERSION)`: `MAJOR.MINOR.PATCH`, no suffix. It reaches the
binary (`webhmid --version`), `GET /api/v1/version`, every package (name and control data), the front
end's `package.json` and lockfile, the top section of `CHANGELOG.md`, and the tag (`v` + the version).
A unit test and the release workflow both compare them; the workflow refuses a tag that is not
`v` + the CMake version.

### 2. One version per interface, in its own document

| Interface | Document | Version | Wire / path form |
|---|---|---|---|
| HTTP API | `docs/api/openapi.json` | `info.version`, `MAJOR.MINOR.PATCH` | `/api/v<MAJOR>/`; `api` of `/api/v1/version` |
| WebSocket protocol | `docs/api/telemetry-websocket.json` | `info.version`, `MAJOR.MINOR.PATCH` | `"v":<MAJOR>` of every message (`kProtocolVersion`) |
| Configuration | `docs/config/webhmi-config.schema.json` | top-level `version` | none: a file has no version of its own |
| Bridge contract | `include/webhmi/bridge/contract.h` | `kVersionMajor.kVersionMinor` | the region header, `bridge` of `/api/v1/version` |

The rules are those of semantic versioning, for each interface: **major** when a client or a peer that
worked stops working (a field removed or changed in meaning, a request refused that was taken, a layout
changed); **minor** when something is added that an old client ignores; **patch** when the document is
corrected or clarified and nothing that could be observed changes. (The bridge has no patch: its
header is the layout, and a layout that is not changed is not edited.) A client ignores the fields it
does not know (stated in each document), which is what makes a minor compatible.

At `1.0.0` the four are `1.0.0`, `1.0.0`, `1.0.0` and `1.0`. **Agreement**, which a test holds:

1. each interface's version is what the code says it is: the API's major is the one in every path of
   the document and in `/api/v1/version`; the WebSocket's is `kProtocolVersion`; the bridge's is the
   pair the program reports and writes in the region header;
2. **no interface is newer than the product** (as a semantic version) and the product's major is not
   smaller than any interface's: a release cannot say it has an interface that it has not got;
3. the product's version is the same everywhere section 1 lists.

### 3. The freeze: a lock of what each version was

`docs/interfaces.lock.json` lists, for each interface, for each of its versions that was ever released,
the SHA-256 of the document's **canonical form**: a JSON document parsed and written without space (the
keys of an object in order), the header with its comments and spacing removed (so that reformatting is
not a change and anything else is). A test computes the digest of every document as it is now, with this
tree's own SHA-256, and fails when

* the current version has no entry (a version was raised and nobody froze it), or
* its entry is not the digest (the document **changed and the version did not**), or
* there is an entry for a version that is newer than the document's.

The message says which interface, what the digest is now, and what to do: raise the version by the
rule of section 2 and add the entry, never edit one. What this does not do, and the ADR does not
pretend it does: it cannot tell a minor from a major (a person judges that), and an entry of a released
version can be edited by someone who wants to. That edit is a line in a file named for what it
freezes, in a diff that is reviewed; a check against the previous tag was weighed and left out (below).

### 4. Changelog and notes

`CHANGELOG.md` follows *Keep a Changelog*: a section per version, `## [x.y.z] - date`, and for each
interface what changed. The notes of a release are generated, not written at the time: the section of
the version, then `docs/release-limits.md` (what the release was and was not tested on), unedited. The
same limits are in the README and, risk by risk, in `docs/hardware-validation.md`; a test keeps the notes'
text and the README's statement from drifting apart.

### 5. What is installed, and the packages

The layout is that of a package of a distribution, with the prefix `/usr` (the units name
`/usr/bin/webhmid`: with another prefix their `ExecStart=` is edited, which `deploy/README.md` says):

| What | Where |
|---|---|
| `webhmid`, `webhmi-passwd` | `<prefix>/bin` |
| the three units | `<prefix>/lib/systemd/system` |
| the example configuration | `/etc/webhmi/webhmi.json` (`CMAKE_INSTALL_FULL_SYSCONFDIR`; a conffile of the `.deb`) |
| the front end, when one is given (`-DWEBHMI_WEB_DIST=<dir>`, the output of `npm run package`) | `<prefix>/share/webhmi/web` |
| README, CHANGELOG, `docs/release-limits.md`, `docs/hardware-validation.md`, `deploy/README.md`, `LICENSE`, the licences of section 6 | `<prefix>/share/doc/webhmi` |

**Not packaged:** the RT simulator, the evaluator, the load generator and the benchmarks (they are
tools of the validation, run from a checkout, as `hardware-validation.md` says); GoogleTest; Mongoose;
the tests.

CPack makes a `.tar.gz` (without a top-level directory: it is a root file system to extract with
`tar -C /`, or into an image) and a `.deb`, per architecture: `armv7` (`armhf`), `aarch64` (`arm64`) and,
for the host, `x86_64` (`amd64`), which is not a release artifact and is what the CI runs natively.
`CPACK_SET_DESTDIR` is on. `Depends:` names `libc6` and `libstdc++6` with a minimum version
**checked against what the binary asks for** (its highest `GLIBC_` and `GLIBCXX_` symbol versions), so
that the declaration cannot be lower than the truth. A package built with `WEBHMI_WITH_MONGOOSE=ON`
is refused (the install step fails).

What the tests do: `cmake --install` into a staging directory and run `webhmid --version` and
`--print-config` from there (under `qemu-user` for ARM); and for each **package**, list what is in it and
compare with the manifest in `tests/package/`, so that a file that is missing (the `/etc` case above) or
one that is extra fails. What the manifest does not know (the files of the front end) is computed from
the directory it was given.

### 6. Licences

`licenses/inventory.json` is the inventory: for each dependency its name, version, licence (SPDX), where
it is from, the commit (those fetched by CMake), how it is used (`compiled into the daemon`, `bundled
into the front end`, `tests only`, `build tool`, `comparison only`) and whether it is **shipped**. The
licence text of what is shipped is in `licenses/` and goes in every package, with the inventory.
Two checks: a test of the C++ side compares the inventory with `cmake/WebhmiDependencies.cmake` (every
`webhmi_declare` is there, with its tag and commit, and the text of each licence file is the one of the
fetched source) and refuses an inventory that ships Mongoose; a script of the front end's job compares it
with `web/package.json` and the lockfile (every dependency, its version and its licence) and with what
`npm ci` installed.

### 7. The release workflow

`release.yml` starts on a tag `v*`, **and** by hand (`workflow_dispatch`), **and** on a pull request that
touches the packaging or the workflow itself: only the tag publishes. The same jobs run in the three:
check that the tag, the CMake version and the changelog agree; build the front end; build, test and
package for armv7 and aarch64 (the test of staging and the manifest, under `qemu-user`, on the package
that was made and not on the build tree); make `SHA256SUMS` and check it; make the notes. The last job
creates the GitHub release **only on a tag**, with the only `contents: write` of the file, and fails
rather than replace one that exists. In the other two it uploads the files as artifacts of the run and
writes the notes in its summary. The logic is in scripts of `scripts/` that a person runs on a host (the
tests of them run in the CI), so that the file of the workflow only orders them.

## Consequences

* The versions of the four interfaces are a thing the release says out loud, and a change to one of
  them cannot reach `main` without a line that a reviewer reads in `docs/interfaces.lock.json`.
* The bridge keeps its meaning: an RT side built with `1.0` is not told it is out of date because the
  web side has a new feature.
* The packages are a root file system. Extracting the tarball over a configured machine replaces
  `/etc/webhmi/webhmi.json`; the `.deb` does not (it is a conffile).
* **What the release does not have:** no signature (the checksums say that the files are the ones the
  workflow made, not who made them), no package for a distribution other than Debian's format, no
  installation of the `.deb` on a real board and no start of a unit under a real `systemd` (this
  environment and the runners' are not the board; both are in `hardware-validation.md`).
* A `1.x` that raises an interface's version has a line to add in the lock and in the changelog; a `2.0.0`
  has the rest of what a major means, written then.

## As built

What the design above became, where it is not just the design:

* **Scripts** (`scripts/`): `release-version.sh` (the `project()` version), `release-check.sh` (tag,
  version and changelog agree), `release-notes.sh` (the section of the changelog, then
  `docs/release-limits.md` unedited, then how to check the files), `release-checksums.sh` (`SHA256SUMS`,
  refusing a directory with anything but packages in it), `release-ci-status.sh` (whether CI passed
  for a commit, from the answer of the runs API) and `package.sh` (one architecture: configure for
  `/usr`, build, CPack, then `check-package.sh` on both files). `tests/release/test-release-scripts.sh`
  runs them on trees made for the purpose, as the ctest `release_scripts` (it needs `jq`, which the
  runners have).
* **Jobs**: `check`, `web`, `package` (armv7, aarch64) and `publish`. Only the **push of a tag** publishes:
  a run started by hand on a tag has `github.ref_type == 'tag'` too, so the event is part of the
  condition. For a tag, `check` also requires that the commit be an ancestor of `origin/main` and that a
  run of `CI` have passed for it; for the other two events the tag it checks is `v` plus the version
  of the project. The last step is `scripts/release-publish.sh`: if the tag has no release it creates
  one (with `--verify-tag`: a tag that is not there is not made), and if it has one it **adds the files**
  and leaves its text alone, because the web of GitHub makes the tag and the release together and the
  release is there by the time the workflow gets to it. Nothing is replaced (no `--clobber`), a file the
  release already has is an error, and at the end the release is asked for its files and the step
  fails if one of ours is not there. In a run that does not publish, the same script runs with
  `--dry-run`, which asks GitHub the same question and changes nothing.
* **Making a release.** Push the tag with git (`git tag vX.Y.Z && git push origin vX.Y.Z`) from a commit of
  `main` whose CI has finished and passed: the first job refuses a commit without a passed `CI` run,
  and a tag that was pushed too soon is run again with *Re-run failed jobs* on the run, which is why
  a failed run is not deleted. Creating the tag and the release in the web of GitHub also works: the
  workflow adds the packages and `SHA256SUMS` to that release. The workflow that runs is the one of the
  commit that is tagged.
* **x86-64** is not a release artifact (the target is ARM): `package.sh --arch x86_64` exists to run the
  same steps on a host.
* **Licences**: the entry of Vite in the inventory keeps only the head of Vite's licence file, because
  what the bundle has of Vite is its module-preload helper; the rest of that file is for what Vite
  bundles into itself.
* **Not tried before a tag:** the step that creates the release, and `release-ci-status.sh` against the
  live API (its tests use the answers' shape, not the service). Both are a few lines; every other step
  runs in the pull request and by hand.

## Alternatives considered

**The same version in all five places.** What the roadmap says. Rejected for the reason in the context:
the bridge's version would no longer say when the layout changed, and the WebSocket's would have a
patch number it can never use on the wire.

**Compare with the previous tag in CI.** It would catch the edit of a released entry of the lock.
Rejected for 1.0.0: there is no previous tag to compare with, the check would be the one piece of the
release that has never run, and it needs the history of git on every runner. It can be added at `1.1.0`,
where it can be tried.

**Hash the files with a tool of the shell.** A script with `sha256sum` and `jq` would be a second
implementation of the canonical form, in another language, and a check that runs only where the
script does. The test uses the tree's own SHA-256 and JSON, so it runs in every `ctest` of every
configuration the CI builds, the ARM ones included.

**Declare `Depends:` with `dpkg-shlibdeps`.** It needs the target's `libc6` package installed as a
foreign architecture to look the symbols up; the check against the binary's own symbols needs `readelf`.

**RPM, IPK, a Yocto recipe or a Buildroot package.** The integrator's (D9, [ADR-0006](0006-scope-without-target-hardware.md)):
what they build against is a tarball with the layout above and the install rules.

**A workflow that cannot be tried until the tag.** The worst place to find that the checksums or the
notes are wrong is the release that nobody can take back; hence the hand-started and pull-request runs
that stop short of publishing.
