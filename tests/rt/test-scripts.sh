#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The command lines of the scripts of tests/rt, which a machine without cyclictest, wrk or
# stress-ng can check: --help works, and what is wrong with a command line is refused with exit
# status 2 before anything is started. What the scripts do with the tools is E7.3, run by hand.
#
#   tests/rt/test-scripts.sh        (ctest runs it as rt_scripts_command_lines)

set -u

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
failed=0

expect() {  # expect STATUS DESCRIPTION COMMAND...
    local want=$1 what=$2
    shift 2
    local got=0
    "$@" > /dev/null 2>&1 || got=$?
    if [ "$got" -ne "$want" ]; then
        echo "FAIL: $what: exit $got, wanted $want: $*" >&2
        failed=1
    fi
}

for script in run-cyclictest run-validation load-http load-stress; do
    expect 0 "$script --help" "$here/$script.sh" --help
    expect 2 "$script with an option it does not know" "$here/$script.sh" --no-such-option
done

# run-cyclictest
expect 2 "no --out" "$here/run-cyclictest.sh" --duration 5
expect 2 "a duration that is not a number" "$here/run-cyclictest.sh" --out /tmp/x.json --duration soon
expect 2 "a duration of 0" "$here/run-cyclictest.sh" --out /tmp/x.json --duration 0
expect 2 "a priority above 99" "$here/run-cyclictest.sh" --out /tmp/x.json --priority 100
expect 2 "a CPU set backwards" "$here/run-cyclictest.sh" --out /tmp/x.json --cpus 3-1

# load-http
expect 2 "no --url" "$here/load-http.sh" --duration 5
expect 2 "more threads than connections" "$here/load-http.sh" --url http://127.0.0.1:1/ --connections 1 --threads 2
expect 2 "a connection count of 0" "$here/load-http.sh" --url http://127.0.0.1:1/ --connections 0

# load-stress
expect 2 "no profile" "$here/load-stress.sh" --duration 5
# (a duration of one second: if a script ever accepted what it must refuse, it would be one second of stress and not the default minute)
expect 2 "a profile that is not one" "$here/load-stress.sh" --profile enormous --duration 1
expect 2 "a duration that is not a number" "$here/load-stress.sh" --profile light --duration x
expect 0 "the profile none, which does nothing" "$here/load-stress.sh" --profile none

# run-validation: the reason is checked too, since the status is the same for all of them
expect_says() {  # expect_says TEXT DESCRIPTION COMMAND...: exit status 2 and TEXT on stderr
    local text=$1 what=$2
    shift 2
    local got=0 err
    err=$("$@" 2>&1 > /dev/null) || got=$?
    if [ "$got" -ne 2 ] || ! grep -q -- "$text" <<< "$err"; then
        echo "FAIL: $what: exit $got, stderr '$err', wanted 2 and '$text': $*" >&2
        failed=1
    fi
}
expect_says "are needed" "no --build-dir" "$here/run-validation.sh" --out /tmp/webhmi-rt-out
expect_says "is not an executable" "a build directory that has no executables" \
    "$here/run-validation.sh" --build-dir /nonexistent --out /tmp/webhmi-rt-out
expect_says "--profile is dedicated" "a profile that does not exist" \
    "$here/run-validation.sh" --build-dir /nonexistent --out /tmp/webhmi-rt-out --profile turbo
expect_says "must be a whole number" "a duration that is not a number" \
    "$here/run-validation.sh" --build-dir /nonexistent --out /tmp/webhmi-rt-out --duration soon

if [ "$failed" -eq 0 ]; then
    echo "tests/rt: the command lines are as promised"
fi
exit "$failed"
