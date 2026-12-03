#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Runs the libFuzzer programs of tests/fuzz (docs/adr/0008, section 7), each from a copy of its
# seed corpus, for a fixed number of runs with a fixed seed. A number of runs and not a time
# limit: a time limit makes what is covered depend on the machine, and CI would then pass on a
# fast runner what it fails on a slow one. For a long local pass, raise --runs.
#
#   scripts/fuzz.sh [--build-dir DIR] [--runs N] [--seed N] [--only TARGET ...]
#
#   --build-dir DIR   a build with -DWEBHMI_FUZZ=ON (default: build-fuzz), made with
#                     CC=clang CXX=clang++ and
#                     -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,fuzzer-no-link"
#   --runs N          inputs tried by each target (default: 20000)
#   --seed N          the seed of libFuzzer's generator (default: 1)
#   --only TARGET     only this target, as many times as given
#
# What a run finds is left in <build-dir>/fuzz-artifacts/<target>/, which is where to take it from
# and put it into tests/fuzz/corpus/<target>/ under a name that says what it was.
#
# Exit status: 0 if no target found anything, 1 if one did, 2 if it could not be run.

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

build_dir=build-fuzz
runs=20000
seed=1
only=()

usage() {
    sed -n '/^# Runs the libFuzzer/,/^# Exit status/p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) build_dir=${2:?}; shift 2 ;;
        --runs) runs=${2:?}; shift 2 ;;
        --seed) seed=${2:?}; shift 2 ;;
        --only) only+=("${2:?}"); shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "fuzz: unknown option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

case "$runs$seed" in
    *[!0-9]*|'') echo "fuzz: --runs and --seed are whole numbers" >&2; exit 2 ;;
esac

programs=("$build_dir"/tests/fuzz/webhmi-fuzz-*)
[ -e "${programs[0]}" ] || { echo "fuzz: no webhmi-fuzz-* in $build_dir/tests/fuzz (built with -DWEBHMI_FUZZ=ON?)" >&2; exit 2; }

scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT

failed=0
for program in "${programs[@]}"; do
    target=${program##*/webhmi-fuzz-}
    [ "$target" != replay ] || continue
    if [ ${#only[@]} -gt 0 ] && [[ ! " ${only[*]} " == *" $target "* ]]; then
        continue
    fi
    corpus="tests/fuzz/corpus/$target"
    [ -d "$corpus" ] || { echo "fuzz: $target has no corpus in $corpus" >&2; failed=1; continue; }
    work="$scratch/$target"
    artifacts="$build_dir/fuzz-artifacts/$target"
    mkdir -p "$work" "$artifacts"
    cp "$corpus"/* "$work/"
    echo "fuzz: $target: $runs runs, seed $seed"
    if ! ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=print_stacktrace=1 \
         "$program" -runs="$runs" -seed="$seed" -max_len=4096 -timeout=10 \
         -artifact_prefix="$artifacts/" "$work" > "$scratch/$target.log" 2>&1; then
        echo "fuzz: $target: FOUND SOMETHING (kept in $artifacts)" >&2
        tail -30 "$scratch/$target.log" | sed 's/^/    /' >&2
        failed=1
    else
        tail -1 "$scratch/$target.log" | sed "s/^/fuzz: $target: /"
    fi
done
exit "$failed"
