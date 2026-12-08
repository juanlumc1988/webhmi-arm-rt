#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Whether a tag may be a release (docs/adr/0009, sections 1 and 7): it is `v` and a version of three
# numbers, it is the version of the CMake project, and the changelog has the section of that version
# with a date. The rest of what has to agree (the front end's version, the interfaces and their lock)
# is a unit test, which the CI of the tagged commit has run.
#
#   scripts/release-check.sh v1.0.0
#
#   WEBHMI_ROOT   the tree to read (default: the one this script is in)

set -euo pipefail

tag=${1:?usage: release-check.sh vX.Y.Z}
root=${WEBHMI_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
failed=0
problem() { echo "release-check: $*" >&2; failed=1; }

if [[ ! "$tag" =~ ^v[0-9]+\.[0-9]+\.[0-9]+$ ]]; then
    problem "'$tag' is not v<major>.<minor>.<patch>: a tag with a suffix is not a release of this workflow"
fi
version=$(WEBHMI_ROOT="$root" "$here/release-version.sh") || exit 1
if [ "$tag" != "v$version" ]; then
    problem "the tag is $tag and the CMake project is version $version"
fi
if ! grep -E -q "^## \\[${version//./\\.}\\] - [0-9]{4}-[0-9]{2}-[0-9]{2}\$" "$root/CHANGELOG.md"; then
    problem "CHANGELOG.md has no section '## [$version] - YYYY-MM-DD'"
fi
if [ ! -s "$root/docs/release-limits.md" ]; then
    problem "docs/release-limits.md is missing or empty: the notes of a release say what it was not tested on"
fi
[ "$failed" -eq 0 ] && echo "release-check: $tag is the version of the project, and the changelog and the limits are there"
exit "$failed"
