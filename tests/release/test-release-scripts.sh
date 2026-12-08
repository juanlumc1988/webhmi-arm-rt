#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The scripts that the release workflow runs (docs/adr/0009, section 7), tried on trees made for the
# purpose and on this one: the version, the check of a tag, the notes with their limits and their
# links, the checksums, and whether CI passed for a commit. A workflow cannot be tried before its tag
# except by hand, so what it runs has to be tried on its own.

set -uo pipefail

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
scripts=$repo/scripts
work=$(mktemp -d "${TMPDIR:-/tmp}/webhmi-release-test.XXXXXX")
trap 'rm -rf -- "$work" 2>/dev/null || true' EXIT
failed=0
count=0

# check <what> <exit status wanted> <command...>: the command's output is kept in $out.
check() {
    local what=$1 want=$2
    shift 2
    count=$((count + 1))
    out=$("$@" 2>&1)
    local rc=$?
    if [ "$rc" -ne "$want" ]; then
        echo "FAIL: $what (exit $rc, wanted $want)"
        printf '%s\n' "$out" | sed 's/^/    /'
        failed=1
    fi
}
has() {      # has <what> <text>: $out has it
    count=$((count + 1))
    if ! grep -F -q -- "$2" <<<"$out"; then echo "FAIL: $1: no '$2' in:"; printf '%s\n' "$out" | sed 's/^/    /'; failed=1; fi
}
lacks() {    # lacks <what> <text>: $out does not have it
    count=$((count + 1))
    if grep -F -q -- "$2" <<<"$out"; then echo "FAIL: $1: '$2' is in:"; printf '%s\n' "$out" | sed 's/^/    /'; failed=1; fi
}
lacks_line() {    # lacks_line <what> <line>: $out has no line that is exactly this (a '## X' does not contain '# X')
    count=$((count + 1))
    if grep -F -x -q -- "$2" <<<"$out"; then echo "FAIL: $1: the line '$2' is in:"; printf '%s\n' "$out" | sed 's/^/    /'; failed=1; fi
}

# A tree of version 2.0.0, with a changelog of two releases and a limits file with relative links.
make_tree() {
    local dir=$1
    mkdir -p "$dir/docs"
    printf 'cmake_minimum_required(VERSION 3.20)\nproject(webhmi-arm-rt VERSION 2.0.0 LANGUAGES CXX)\n' > "$dir/CMakeLists.txt"
    cat > "$dir/CHANGELOG.md" <<'EOT'
# Changelog

## [Unreleased]

Nothing yet.

## [2.0.0] - 2027-01-02

The second one, see [the doc](docs/thing.md#part) and [a site](https://example.org/a).

### Added

- Something new.

## [1.0.0] - 2026-12-08

The first one.

[2.0.0]: https://example.org/releases/v2.0.0
[1.0.0]: https://example.org/releases/v1.0.0
EOT
    cat > "$dir/docs/release-limits.md" <<'EOT'
<!-- a comment -->

# What this release was and was not tested on

It was not run on a board. See [the decision](adr/0001-x.md) and [the deployment](../deploy/README.md) and [top](#top).
EOT
}

tree=$work/tree
make_tree "$tree"

# ---- The version ---------------------------------------------------------------------------------------
check "the version is the CMake one" 0 env WEBHMI_ROOT="$tree" "$scripts/release-version.sh"
[ "$out" = "2.0.0" ] || { echo "FAIL: version printed '$out'"; failed=1; }
mkdir -p "$work/v2" && printf 'project(webhmi-arm-rt VERSION 1.2.3)\nproject(webhmi-arm-rt VERSION 1.2.4)\n' > "$work/v2/CMakeLists.txt"
check "two project() calls are not a version" 1 env WEBHMI_ROOT="$work/v2" "$scripts/release-version.sh"
mkdir -p "$work/v3" && printf 'project(other VERSION 1.2.3)\n' > "$work/v3/CMakeLists.txt"
check "no project() of ours is not a version" 1 env WEBHMI_ROOT="$work/v3" "$scripts/release-version.sh"
check "the real version is a version" 0 "$scripts/release-version.sh"
[[ "$out" =~ ^[0-9]+\.[0-9]+\.[0-9]+$ ]] || { echo "FAIL: the real version is '$out'"; failed=1; }

# ---- A tag ----------------------------------------------------------------------------------------------------
check "the tag of the version, with its section, is a release" 0 env WEBHMI_ROOT="$tree" "$scripts/release-check.sh" v2.0.0
check "another version is not" 1 env WEBHMI_ROOT="$tree" "$scripts/release-check.sh" v1.0.0
has "it says which" "the CMake project is version 2.0.0"
check "no v is not" 1 env WEBHMI_ROOT="$tree" "$scripts/release-check.sh" 2.0.0
check "a suffix is not" 1 env WEBHMI_ROOT="$tree" "$scripts/release-check.sh" v2.0.0-rc1
check "two numbers are not" 1 env WEBHMI_ROOT="$tree" "$scripts/release-check.sh" v2.0
cp -r "$tree" "$work/nosection"; sed -i 's/^## \[2.0.0\] - .*/## [2.0.1] - 2027-01-02/' "$work/nosection/CHANGELOG.md"
check "a changelog with no section of the version is not" 1 env WEBHMI_ROOT="$work/nosection" "$scripts/release-check.sh" v2.0.0
cp -r "$tree" "$work/nodate"; sed -i 's/^## \[2.0.0\] - .*/## [2.0.0]/' "$work/nodate/CHANGELOG.md"
check "a section with no date is not" 1 env WEBHMI_ROOT="$work/nodate" "$scripts/release-check.sh" v2.0.0
cp -r "$tree" "$work/nolimits"; : > "$work/nolimits/docs/release-limits.md"
check "no limits is not" 1 env WEBHMI_ROOT="$work/nolimits" "$scripts/release-check.sh" v2.0.0
check "this tree's own version is a release" 0 "$scripts/release-check.sh" "v$("$scripts/release-version.sh")"

# ---- The notes -----------------------------------------------------------------------------------------------
check "the notes of 2.0.0" 0 env WEBHMI_ROOT="$tree" "$scripts/release-notes.sh" 2.0.0
has "the section" "The second one"
has "its list" "- Something new."
lacks "the heading of the release, which is its title" "## [2.0.0]"
lacks "the other release" "The first one"
lacks "the unreleased part" "Nothing yet"
lacks "the link references at the foot" "https://example.org/releases"
has "the limits, under a title of their own" "## What this release was and was not tested on"
has "the limits" "It was not run on a board."
lacks_line "the limits' own title (it is the heading above)" "# What this release was and was not tested on"
lacks "a comment of the limits file" "a comment"
has "a link of the changelog, made absolute" "(https://github.com/juanlumc1988/webhmi-arm-rt/blob/v2.0.0/docs/thing.md#part)"
has "a link that was absolute, as it was" "(https://example.org/a)"
has "a link of docs/, made absolute" "(https://github.com/juanlumc1988/webhmi-arm-rt/blob/v2.0.0/docs/adr/0001-x.md)"
has "a link that goes up, made absolute" "(https://github.com/juanlumc1988/webhmi-arm-rt/blob/v2.0.0/deploy/README.md)"
has "an anchor, as it was" "(#top)"
has "how to check" "sha256sum -c SHA256SUMS"
[ -n "$out" ] && [ "${out:0:1}" != $'\n' ] || { echo "FAIL: the notes start with a blank line"; failed=1; }
check "a base of another place" 0 env WEBHMI_ROOT="$tree" WEBHMI_NOTES_BASE=https://example.org/base "$scripts/release-notes.sh" 2.0.0
has "its links" "(https://example.org/base/docs/adr/0001-x.md)"
check "a version with no section has no notes" 1 env WEBHMI_ROOT="$tree" "$scripts/release-notes.sh" 3.0.0
check "a version of 2.0 is not 2.0.0" 1 env WEBHMI_ROOT="$tree" "$scripts/release-notes.sh" 2.0
cp -r "$tree" "$work/empty"; sed -i '/^The second one/,/^- Something new\./d' "$work/empty/CHANGELOG.md"
check "an empty section has no notes" 1 env WEBHMI_ROOT="$work/empty" "$scripts/release-notes.sh" 2.0.0
check "no limits, no notes" 1 env WEBHMI_ROOT="$work/nolimits" "$scripts/release-notes.sh" 2.0.0

# ---- What this tree says about itself --------------------------------------------------------------------------
version=$("$scripts/release-version.sh")
check "the notes of this release" 0 "$scripts/release-notes.sh" "$version"
notes=$out
has "the notes say it" "was not run on a board"
count=$((count + 1))
if grep -E -q '\]\((\.|[a-zA-Z0-9_-]+/|[a-zA-Z0-9_-]+\.md)' <<<"$notes"; then
    echo "FAIL: the notes have a relative link:"; grep -E '\]\((\.|[a-zA-Z0-9_-]+/|[a-zA-Z0-9_-]+\.md)' <<<"$notes" | sed 's/^/    /'; failed=1
fi
# The one sentence that says what the release is not, in the places that say it.
for file in README.md docs/release-limits.md docs/hardware-validation.md; do
    count=$((count + 1))
    grep -q "was not run on a board" "$repo/$file" || { echo "FAIL: $file does not say that the release was not run on a board"; failed=1; }
done

# ---- The checksums ---------------------------------------------------------------------------------------------
sums=$work/sums
mkdir -p "$sums"
printf 'b' > "$sums/webhmi-arm-rt-2.0.0-aarch64.tar.gz"
printf 'a' > "$sums/webhmi-arm-rt_2.0.0_armhf.deb"
printf 'c' > "$sums/webhmi-arm-rt-2.0.0-armv7.tar.gz"
check "the checksums of three packages" 0 "$scripts/release-checksums.sh" "$sums"
[ "$(wc -l < "$sums/SHA256SUMS")" -eq 3 ] || { echo "FAIL: SHA256SUMS has not three lines"; failed=1; }
[ "$(cut -d' ' -f3 "$sums/SHA256SUMS" | LC_ALL=C sort -c 2>&1; echo $?)" = "0" ] || { echo "FAIL: SHA256SUMS is not in the order of the names"; failed=1; }
check "and they check, where the user will check them" 0 bash -c "cd '$sums' && sha256sum -c SHA256SUMS"
printf 'tampered' > "$sums/webhmi-arm-rt_2.0.0_armhf.deb"
check "a file that changed does not check" 1 bash -c "cd '$sums' && sha256sum -c SHA256SUMS"
check "and the script makes the sums of what is there" 0 "$scripts/release-checksums.sh" "$sums"
printf 'notes' > "$sums/release-notes.md"
check "the notes may be beside the packages" 0 "$scripts/release-checksums.sh" "$sums"
printf 'x' > "$sums/stray.txt"
check "a file that is not a package is refused" 1 "$scripts/release-checksums.sh" "$sums"
mkdir -p "$work/none"
check "no package, no release" 1 "$scripts/release-checksums.sh" "$work/none"

# ---- Whether CI passed for the commit -----------------------------------------------------------------------
if command -v jq >/dev/null; then
    runs() {   # runs <name> <status> <conclusion> <sha>
        printf '{"total_count":1,"workflow_runs":[{"name":"%s","status":"%s","conclusion":%s,"head_sha":"%s"}]}' \
            "$1" "$2" "$3" "$4"
    }
    sha=0123456789abcdef0123456789abcdef01234567
    other=fedcba9876543210fedcba9876543210fedcba98
    check "CI passed" 0 bash -c "$(declare -f runs); runs CI completed '\"success\"' $sha | '$scripts/release-ci-status.sh' $sha"
    check "CI failed" 1 bash -c "$(declare -f runs); runs CI completed '\"failure\"' $sha | '$scripts/release-ci-status.sh' $sha"
    has "it says what it found" "CI: completed failure"
    check "CI still running" 1 bash -c "$(declare -f runs); runs CI in_progress null $sha | '$scripts/release-ci-status.sh' $sha"
    check "another workflow passed, CI did not run" 1 bash -c "$(declare -f runs); runs Release completed '\"success\"' $sha | '$scripts/release-ci-status.sh' $sha"
    check "CI passed for another commit" 1 bash -c "$(declare -f runs); runs CI completed '\"success\"' $other | '$scripts/release-ci-status.sh' $sha"
    check "no runs at all" 1 bash -c "echo '{\"total_count\":0,\"workflow_runs\":[]}' | '$scripts/release-ci-status.sh' $sha"
    check "an answer that is not what was asked" 1 bash -c "echo '{\"message\":\"Not Found\"}' | '$scripts/release-ci-status.sh' $sha"
    check "a failed run beside one that passed" 0 bash -c "echo '{\"workflow_runs\":[{\"name\":\"CI\",\"status\":\"completed\",\"conclusion\":\"failure\",\"head_sha\":\"$sha\"},{\"name\":\"CI\",\"status\":\"completed\",\"conclusion\":\"success\",\"head_sha\":\"$sha\"}]}' | '$scripts/release-ci-status.sh' $sha"
else
    echo "FAIL: jq is needed to try release-ci-status.sh"
    failed=1
fi

if [ "$failed" -eq 0 ]; then
    echo "release scripts: $count checks ok"
fi
exit "$failed"
