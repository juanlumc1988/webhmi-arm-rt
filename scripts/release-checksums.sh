#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The checksums of a release's files (docs/adr/0009, section 7): SHA256SUMS in the directory, one line
# for each package (a .tar.gz or a .deb), in the order of their names, and then the file is checked
# the way a user will check it. Refuses a directory with no package, and one with a file that is not a
# package (it would be published without a checksum).
#
#   scripts/release-checksums.sh DIR

set -euo pipefail

dir=${1:?usage: release-checksums.sh DIR}
cd "$dir"

shopt -s nullglob
packages=(*.tar.gz *.deb)
if [ "${#packages[@]}" -eq 0 ]; then
    echo "release-checksums: no package in $dir" >&2
    exit 1
fi
for file in *; do
    case "$file" in
        *.tar.gz | *.deb | SHA256SUMS | release-notes.md) ;;
        *) echo "release-checksums: $file is not a package, and would have no checksum" >&2; exit 1 ;;
    esac
done
printf '%s\n' "${packages[@]}" | LC_ALL=C sort | xargs sha256sum > SHA256SUMS
sha256sum -c --quiet SHA256SUMS
cat SHA256SUMS
