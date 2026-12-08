#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The product's version: the one of the CMake project() call, which is the single source of it
# (docs/adr/0009, section 1). Prints it, as major.minor.patch.
#
#   WEBHMI_ROOT   the tree to read (default: the one this script is in); the tests of the release
#                 scripts point it at a copy.

set -euo pipefail

root=${WEBHMI_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}
version=$(sed -n -E 's/^project\(webhmi-arm-rt VERSION ([0-9]+\.[0-9]+\.[0-9]+)( .*)?\)$/\1/p' "$root/CMakeLists.txt")
if [ -z "$version" ] || [ "$(printf '%s\n' "$version" | wc -l)" -ne 1 ]; then
    echo "release-version: no single project(webhmi-arm-rt VERSION x.y.z) in $root/CMakeLists.txt" >&2
    exit 1
fi
printf '%s\n' "$version"
