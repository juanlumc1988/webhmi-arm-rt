#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# scripts/stress.sh against a stand-in for the unit tests that passes, fails or is not there, so that
# what it says about a failure (the one thing it is for) is itself checked.
#
#   tests/test-stress.sh        (ctest runs it as stress_script)

set -u

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
stress="$here/../scripts/stress.sh"
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT
failed=0

check() {  # check WANT_STATUS DESCRIPTION OUTPUT_PATTERN COMMAND...
    local want=$1 what=$2 pattern=$3
    shift 3
    local out
    out=$("$@" 2>&1)
    local got=$?
    if [ "$got" -ne "$want" ]; then
        echo "FAIL: $what: exit $got, wanted $want" >&2
        failed=1
    fi
    if ! printf '%s' "$out" | grep -q -- "$pattern"; then
        echo "FAIL: $what: the output has no '$pattern':" >&2
        printf '%s\n' "$out" >&2
        failed=1
    fi
}

# A build with a program that runs as gtest would, and fails when told to by the filter.
mkdir -p "$work/build/tests" "$work/empty"
cat > "$work/build/tests/webhmi_unit_tests" <<'STANDIN'
#!/usr/bin/env bash
filter=""
for argument in "$@"; do
    case "$argument" in --gtest_filter=*) filter=${argument#--gtest_filter=} ;; esac
done
if [ "$filter" = "Flaky.*" ]; then
    printf '%s\n' "sometimes.cpp:7: Failure" "Expected equality of these values:" "[  FAILED  ] Flaky.Race (3 ms)" "[  FAILED  ] Flaky.Race, where TypeParam = X"
    exit 1
fi
printf '%s\n' "[  PASSED  ] 3 tests."
STANDIN
chmod +x "$work/build/tests/webhmi_unit_tests"

check 0 "--help" "Exit status" "$stress" --help
check 2 "an option it does not know" "bad option" "$stress" --no-such-option
check 2 "a number that is not one" "not a number" "$stress" --jobs many
check 2 "a build with no tests" "build it first" "$stress" --build-dir "$work/empty"
check 0 "tests that pass" "every run passed" \
    "$stress" --build-dir "$work/build" --jobs 2 --repeat 2 --load 0 --cpus 0
check 1 "a test that fails says which, and how many runs" "2 \[  FAILED  \] Flaky.Race" \
    "$stress" --build-dir "$work/build" --filter 'Flaky.*' --jobs 2 --repeat 2 --load 0 --cpus 0
check 1 "and shows the failure" "sometimes.cpp:7: Failure" \
    "$stress" --build-dir "$work/build" --filter 'Flaky.*' --jobs 1 --repeat 1 --load 0 --cpus 0

exit "$failed"
