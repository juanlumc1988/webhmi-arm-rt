#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The RT validation of one profile (E7.1-E7.3, docs/roadmap.md section 7.4): the latency of a
# real-time thread with the web side not there, then with it running and loaded, and the verdict
# of webhmi-rt-eval on the two.
#
#   tests/rt/run-validation.sh --build-dir DIR --out DIR [options]
#
#   --build-dir DIR      where webhmid, webhmi-rt-sim, webhmi-rt-eval (and webhmi-ws-load) are
#   --out DIR            where the results go (made if it is not there; raw data stays out of git)
#   --profile NAME       resource profile of webhmid: dedicated, shared, minimal   (default shared)
#   --duration S         seconds of each of the two measurements                    (default 60)
#   --rt-cpus SET        the CPUs of the real-time side: cyclictest and the simulator  (default: the last)
#   --web-cpus SET       the CPUs of the web side and its load                         (default: all the others)
#   --stress PROFILE     background stress on the web CPUs, in both runs: none, light, medium, heavy
#                                                                                   (default none)
#   --http-connections N wrk connections on /api/v1/status; 0: no HTTP load   (default: 8, or the 4
#                        that the minimal profile admits: a load of more is refused by design)
#   --ws-url URL         also keep this many WebSocket clients on this URL      (needs --ws-clients)
#   --ws-clients N                                                                  (default 0)
#   --deadline-us N      the worst latency may not exceed it                        (default 1000)
#   --max-delta-us N     nor grow over the baseline by more than this               (default 500)
#   --max-p999-us N      nor the 99.9th percentile exceed this                      (default: not checked)
#   --priority P, --interval US, --histogram US   as run-cyclictest.sh
#
# What the "real-time side" is here is webhmi-rt-sim, the simulator: on the target it is the real
# process. A run on a host validates the scripts and nothing about the product (E7.3); only one
# on the hardware, for hours, validates (E7.4). Exit status: 0 the deadline was kept, 1 it was not,
# 2 the run could not be made.

set -euo pipefail

here=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)

build=""
out=""
profile=shared
duration=60
rt_cpus=""
web_cpus=""
stress=none
http_connections=""
ws_url=""
ws_clients=0
deadline=1000
max_delta=500
max_p999=""
priority=80
interval=1000
histogram=1000

while [ $# -gt 0 ]; do
    case "$1" in
        --build-dir)        build=$2; shift 2 ;;
        --out)              out=$2; shift 2 ;;
        --profile)          profile=$2; shift 2 ;;
        --duration)         duration=$2; shift 2 ;;
        --rt-cpus)          rt_cpus=$2; shift 2 ;;
        --web-cpus)         web_cpus=$2; shift 2 ;;
        --stress)           stress=$2; shift 2 ;;
        --http-connections) http_connections=$2; shift 2 ;;
        --ws-url)           ws_url=$2; shift 2 ;;
        --ws-clients)       ws_clients=$2; shift 2 ;;
        --deadline-us)      deadline=$2; shift 2 ;;
        --max-delta-us)     max_delta=$2; shift 2 ;;
        --max-p999-us)      max_p999=$2; shift 2 ;;
        --priority)         priority=$2; shift 2 ;;
        --interval)         interval=$2; shift 2 ;;
        --histogram)        histogram=$2; shift 2 ;;
        --help|-h)          sed -n '6,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        *)                  echo "run-validation: unknown option '$1'" >&2; exit 2 ;;
    esac
done

die() { echo "run-validation: $*" >&2; exit 2; }
[ -n "$build" ] && [ -n "$out" ] || die "--build-dir and --out are needed"
case "$profile" in dedicated|shared|minimal) ;; *) die "--profile is dedicated, shared or minimal" ;; esac
# What the profile admits: its max_connections, so that the load asked for by default is one it will take.
if [ -z "$http_connections" ]; then
    if [ "$profile" = minimal ]; then http_connections=4; else http_connections=8; fi
fi
for pair in "duration:$duration" "deadline-us:$deadline" "max-delta-us:$max_delta" "ws-clients:$ws_clients" \
            "http-connections:$http_connections"; do
    [[ "${pair#*:}" =~ ^[0-9]+$ ]] || die "--${pair%%:*} must be a whole number"
done
[ "$duration" -ge 1 ] || die "--duration must be at least 1"
for exe in webhmid webhmi-rt-sim webhmi-rt-eval; do
    [ -x "$build/$exe" ] || die "'$build/$exe' is not an executable (build it)"
done
if [ "$ws_clients" -gt 0 ]; then
    [ -n "$ws_url" ] || die "--ws-clients needs --ws-url"
    [ -x "$build/webhmi-ws-load" ] || die "'$build/webhmi-ws-load' is not an executable"
fi
if [ "$http_connections" -gt 0 ]; then
    command -v wrk >/dev/null || die "wrk not found (or --http-connections 0)"
fi

# Default CPUs: the last one is the real-time side's, the rest the web side's.
cpu_count=$(nproc)
if [ -z "$rt_cpus" ]; then
    rt_cpus=$((cpu_count - 1))
fi
if [ -z "$web_cpus" ]; then
    if [ "$cpu_count" -ge 2 ]; then web_cpus="0-$((cpu_count - 2))"; else web_cpus=0; fi
fi

mkdir -p "$out"
region="/webhmi-rtval-$$"
pids=()
cleanup() {
    local pid
    for pid in "${pids[@]:-}"; do
        [ -n "$pid" ] && kill "$pid" 2>/dev/null || true
    done
    wait 2>/dev/null || true
}
trap cleanup EXIT

stress_pid=""
start_stress() {
    [ "$stress" = none ] && return 0
    "$here/load-stress.sh" --profile "$stress" --duration $((duration + 10)) --cpus "$web_cpus" &
    stress_pid=$!
    pids+=("$stress_pid")
    sleep 1
}
stop_stress() {
    if [ -n "$stress_pid" ]; then
        # stress-ng starts its workers as children of the script; the whole group goes.
        pkill -P "$stress_pid" 2>/dev/null || true
        kill "$stress_pid" 2>/dev/null || true
        wait "$stress_pid" 2>/dev/null || true
        stress_pid=""
    fi
}

measure() {  # measure FILE
    "$here/run-cyclictest.sh" --out "$1" --duration "$duration" --cpus "$rt_cpus" \
        --priority "$priority" --interval "$interval" --histogram "$histogram"
}

{
    echo "{"
    echo "  \"date\": \"$(date -u +%Y-%m-%dT%H:%M:%SZ)\","
    echo "  \"kernel\": \"$(uname -srv)\","
    echo "  \"machine\": \"$(uname -m)\","
    echo "  \"cpus\": $cpu_count,"
    echo "  \"profile\": \"$profile\", \"duration_s\": $duration, \"rt_cpus\": \"$rt_cpus\", \"web_cpus\": \"$web_cpus\","
    echo "  \"stress\": \"$stress\", \"http_connections\": $http_connections, \"ws_clients\": $ws_clients,"
    echo "  \"deadline_us\": $deadline, \"max_delta_us\": $max_delta, \"priority\": $priority, \"interval_us\": $interval"
    echo "}"
} > "$out/manifest.json"

echo "== 1/2 the real-time side alone (stress: $stress) ==" >&2
start_stress
measure "$out/baseline.json"
stop_stress

echo "== 2/2 with the web side up (profile $profile) and loaded ==" >&2
taskset -c "$rt_cpus" "$build/webhmi-rt-sim" --name "$region" --period-us "$interval" \
    --duration-ms $(((duration + 30) * 1000)) --quiet > "$out/rt-sim.log" 2>&1 &
pids+=("$!")
taskset -c "$web_cpus" "$build/webhmid" --profile "$profile" --port 0 --region "$region" \
    > "$out/webhmid.out" 2> "$out/webhmid.err" &
pids+=("$!")
port=""
for _ in $(seq 1 100); do
    sleep 0.1
    port=$(sed -n 's/.*listening on .*:\([0-9]*\)$/\1/p' "$out/webhmid.out")
    [ -n "$port" ] && break
done
[ -n "$port" ] || { echo "run-validation: webhmid did not start; see $out/webhmid.err" >&2; exit 2; }

start_stress
# The loads last as long as the measurement and the two seconds before it, and a little over, so
# that they end by themselves and say what they did: a load that is killed leaves no figures.
load_pids=()
if [ "$http_connections" -gt 0 ]; then
    threads=$(( http_connections < 2 ? 1 : 2 ))
    "$here/load-http.sh" --url "http://127.0.0.1:$port/api/v1/status" --connections "$http_connections" \
        --threads "$threads" --duration $((duration + 3)) --cpus "$web_cpus" --out "$out/wrk.txt" \
        > /dev/null 2>&1 &
    load_pids+=("$!")
    pids+=("$!")
fi
if [ "$ws_clients" -gt 0 ]; then
    taskset -c "$web_cpus" "$build/webhmi-ws-load" --url "$ws_url" --clients "$ws_clients" \
        --seconds $((duration + 3)) > "$out/ws-load.json" 2> "$out/ws-load.err" &
    load_pids+=("$!")
    pids+=("$!")
fi
sleep 2   # let the load reach its pace before the measurement starts
measure "$out/loaded.json"
load_failed=0
for pid in "${load_pids[@]:-}"; do
    [ -n "$pid" ] && { wait "$pid" || load_failed=1; }
done
stop_stress
cleanup
pids=()
if [ "$load_failed" -ne 0 ]; then
    echo "run-validation: WARNING: a load did not do what it was asked (see wrk.txt, ws-load.json):" >&2
    echo "                the verdict may be for a lighter load than the one asked for" >&2
fi

echo "== verdict ==" >&2
eval_args=(--loaded "$out/loaded.json" --baseline "$out/baseline.json" --deadline-us "$deadline"
           --max-delta-us "$max_delta" --json "$out/verdict.json")
[ -n "$max_p999" ] && eval_args+=(--max-p999-us "$max_p999")
status=0
"$build/webhmi-rt-eval" "${eval_args[@]}" | tee "$out/summary.txt" || status=$?
exit "$status"
