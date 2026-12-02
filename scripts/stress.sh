#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Runs the unit tests the way a CI runner runs them, not the way a developer's machine does: on two
# CPUs, with something else using them, several copies at once, and each test many times. A test
# that waits for a thread that has not been scheduled yet, or reads a counter the instant a peer has
# seen the effect, passes on four idle CPUs for ever and fails a few times in a hundred here. That
#
#
#   scripts/stress.sh [--build-dir DIR] [--filter PATTERN] [--cpus LIST] [--jobs N]
#                     [--repeat N] [--load N]
#
#   --build-dir DIR   a build with the tests (default: build)
#   --filter PATTERN  the gtest filter (default: every test)
#   --cpus LIST       the CPUs the tests may use, as taskset takes them (default: 0,1, which is
#                     what GitHub's runners have)
#   --jobs N          copies of the tests at once (default: 3)
#   --repeat N        times each copy runs each test (default: 10)
#   --load N          busy processes on those CPUs meanwhile (default: 2)
#
# Exit status: 0 if every run of every test passed, 1 if one did not, 2 if it could not be run.

set -euo pipefail

build_dir=build
filter='*'
cpus=0,1
jobs=3
repeat=10
load=2

usage() {
    sed -n '/^# Runs the unit tests/,/^# Exit status/p' "$0" | sed 's/^# \{0,1\}//'
}

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir) build_dir=${2:?}; shift 2 ;;
        --filter)    filter=${2:?};    shift 2 ;;
        --cpus)      cpus=${2:?};      shift 2 ;;
        --jobs)      jobs=${2:?};      shift 2 ;;
        --repeat)    repeat=${2:?};    shift 2 ;;
        --load)      load=${2:?};      shift 2 ;;
        -h|--help)   usage; exit 0 ;;
        *) echo "stress: bad option '$1'" >&2; usage >&2; exit 2 ;;
    esac
done

for number in "$jobs" "$repeat" "$load"; do
    case "$number" in
        ''|*[!0-9]*) echo "stress: '$number' is not a number" >&2; exit 2 ;;
    esac
done

tests="$build_dir/tests/webhmi_unit_tests"
[ -x "$tests" ] || { echo "stress: no $tests (build it first)" >&2; exit 2; }
command -v taskset >/dev/null || { echo "stress: taskset not found" >&2; exit 2; }

work=$(mktemp -d)
pids=()
cleanup() {
    for pid in "${pids[@]}"; do
        kill "$pid" 2>/dev/null || true
    done
    rm -rf "$work"
}
trap cleanup EXIT

# What is using the CPUs meanwhile: busy loops, which is all a CI runner's neighbours amount to.
for _ in $(seq 1 "$load"); do
    taskset -c "$cpus" sh -c 'while :; do :; done' &
    pids+=("$!")
done

echo "stress: $jobs copies x $repeat runs of '$filter' on CPUs $cpus, with $load busy processes"
runs=()
for job in $(seq 1 "$jobs"); do
    taskset -c "$cpus" "$tests" --gtest_filter="$filter" --gtest_repeat="$repeat" \
        >"$work/run-$job.txt" 2>&1 &
    runs+=("$!")
done

failed=0
for run in "${runs[@]}"; do
    wait "$run" || failed=1
done

if [ "$failed" -eq 0 ]; then
    echo "stress: every run passed"
    exit 0
fi
echo "stress: failures, by test and number of runs that failed:" >&2
# gtest names a failed test twice in a run, once as it fails (with the time it took) and once in
# the list at the end: the list is what is counted.
grep -h '^\[  FAILED  \] [A-Za-z]' "$work"/run-*.txt | grep -v ' ms)$' | sed 's/, where .*$//' | sort | uniq -c >&2 || true
echo "stress: the first of them:" >&2
grep -h -m1 -B1 -A6 'Failure$' "$work"/run-*.txt | head -20 >&2 || true
exit 1
