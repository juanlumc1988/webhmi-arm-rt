#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The notes of a release (docs/adr/0009, section 4): the section of the changelog for the version,
# then what the release was and was not tested on, unedited (docs/release-limits.md), then how to check
# the files. Written to the standard output. Fails when the version has no section, or an empty one.
#
#   scripts/release-notes.sh 1.0.0
#
#   WEBHMI_ROOT        the tree to read (default: the one this script is in)
#   WEBHMI_NOTES_BASE  where the relative links of the changelog and of docs/ point to (default: the
#                      files of the tag in this repository on GitHub)

set -euo pipefail

version=${1:?usage: release-notes.sh X.Y.Z}
root=${WEBHMI_ROOT:-$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)}

# From the heading of the version (not printed: it is the title of the release) to the next one,
# without the link references at the foot of the file.
section=$(awk -v heading="## [$version] - " '
    index($0, heading) == 1 { on = 1; next }
    on && /^## \[/          { exit }
    on && /^\[[0-9]+\.[0-9]+\.[0-9]+\]: / { next }
    on                      { print }
' "$root/CHANGELOG.md")
if [ -z "$(printf '%s' "$section" | tr -d '[:space:]')" ]; then
    echo "release-notes: CHANGELOG.md has no section, or an empty one, for $version" >&2
    exit 1
fi
if [ ! -s "$root/docs/release-limits.md" ]; then
    echo "release-notes: docs/release-limits.md is missing or empty" >&2
    exit 1
fi

# A release page is not in the tree, so a link that is relative (to the file it was written in) is
# made absolute, to the files of the tag.
base=${WEBHMI_NOTES_BASE:-https://github.com/juanlumc1988/webhmi-arm-rt/blob/v$version}
absolutize() {   # absolutize <directory of the source, relative to the root, or empty>
    awk -v dir="$1" -v base="$base" '
        function normalise(p,   n, parts, out, i, k, r) {
            n = split(p, parts, "/"); k = 0
            for (i = 1; i <= n; i++) {
                if (parts[i] == "" || parts[i] == ".") continue
                if (parts[i] == "..") { if (k > 0) k--; continue }
                out[++k] = parts[i]
            }
            r = ""
            for (i = 1; i <= k; i++) r = r (i > 1 ? "/" : "") out[i]
            return r
        }
        {
            line = $0; res = ""
            while (match(line, /\]\([^)]*\)/)) {
                pre = substr(line, 1, RSTART - 1)
                target = substr(line, RSTART + 2, RLENGTH - 3)
                line = substr(line, RSTART + RLENGTH)
                if (target !~ /^([a-zA-Z][a-zA-Z0-9+.-]*:|#|\/)/) {
                    anchor = ""
                    cut = index(target, "#")
                    if (cut > 0) { anchor = substr(target, cut); target = substr(target, 1, cut - 1) }
                    trailing = (target ~ /\/$/) ? "/" : ""
                    target = base "/" normalise(dir == "" ? target : dir "/" target) trailing anchor
                }
                res = res pre "](" target ")"
            }
            print res line
        }'
}

printf '%s\n' "$section" | sed '/./,$!d' | sed -e :a -e '/^\n*$/{$d;N;ba' -e '}' | absolutize ""
echo
echo "## What this release was and was not tested on"
echo
# Without its licence comment and its own title, which this heading is.
awk '
    state == 1              { print; next }
    /^<!--/                 { in_comment = 1 }
    in_comment              { if (/-->/) in_comment = 0; next }
    /^[[:space:]]*$/        { next }
    /^# /                   { state = 1; next }
                            { state = 1; print }
' "$root/docs/release-limits.md" | sed '/./,$!d' | absolutize "docs"
echo
echo "## Checking the files"
echo
echo 'Each package is in `SHA256SUMS`: `sha256sum -c SHA256SUMS` in the directory they are in. The checksums'
echo 'say that a file is the one the release workflow made; they are not a signature, and nothing here is signed.'
