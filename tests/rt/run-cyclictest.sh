#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# One cyclictest run, parametrised, with its result as JSON for webhmi-rt-eval (E7.1).
#
#   tests/rt/run-cyclictest.sh --out FILE [options]
#
#   --out FILE         where cyclictest writes its --json (required)
#   --duration S       seconds to measure                              (default 60)
#   --cpus SET         pin the measuring threads here, e.g. 3 or 2-3   (default: not pinned)
#   --threads N        measuring threads: one per CPU of --cpus, or 1  (default)
#   --priority P       SCHED_FIFO priority of the threads              (default 80)
#   --interval US      period of each thread, microseconds             (default 1000)
#   --histogram US     size of the histogram, microseconds             (default 1000)
#
# The threads are real-time (SCHED_FIFO) and lock their memory: the same as the real-time side
# they stand for. That needs root, or CAP_SYS_NICE and a locked-memory limit. A latency over the
# size of the histogram is counted, not binned, and webhmi-rt-eval reports it as the maximum.

set -euo pipefail

out=""
duration=60
cpus=""
threads=""
priority=80
interval=1000
histogram=1000

while [ $# -gt 0 ]; do
    case "$1" in
        --out)       out=$2; shift 2 ;;
        --duration)  duration=$2; shift 2 ;;
        --cpus)      cpus=$2; shift 2 ;;
        --threads)   threads=$2; shift 2 ;;
        --priority)  priority=$2; shift 2 ;;
        --interval)  interval=$2; shift 2 ;;
        --histogram) histogram=$2; shift 2 ;;
        --help|-h)   sed -n '6,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        *)           echo "run-cyclictest: unknown option '$1'" >&2; exit 2 ;;
    esac
done
[ -n "$out" ] || { echo "run-cyclictest: --out is needed" >&2; exit 2; }
command -v cyclictest >/dev/null || { echo "run-cyclictest: cyclictest not found (package rt-tests)" >&2; exit 2; }
for pair in "duration:$duration" "priority:$priority" "interval:$interval" "histogram:$histogram"; do
    [[ "${pair#*:}" =~ ^[0-9]+$ ]] || { echo "run-cyclictest: --${pair%%:*} must be a whole number" >&2; exit 2; }
done
[ "$duration" -ge 1 ] || { echo "run-cyclictest: --duration must be at least 1" >&2; exit 2; }
[ "$priority" -ge 1 ] && [ "$priority" -le 99 ] || { echo "run-cyclictest: --priority is 1 to 99" >&2; exit 2; }

# The number of CPUs in "0-1,3".
count_cpus() {
    local total=0 part lo hi
    IFS=, read -ra parts <<< "$1"
    for part in "${parts[@]}"; do
        if [[ "$part" =~ ^([0-9]+)-([0-9]+)$ ]]; then
            lo=${BASH_REMATCH[1]}; hi=${BASH_REMATCH[2]}
            [ "$hi" -ge "$lo" ] || return 1
            total=$((total + hi - lo + 1))
        elif [[ "$part" =~ ^[0-9]+$ ]]; then
            total=$((total + 1))
        else
            return 1
        fi
    done
    echo "$total"
}
if [ -n "$cpus" ]; then
    n=$(count_cpus "$cpus") || { echo "run-cyclictest: bad CPU set '$cpus'" >&2; exit 2; }
    [ -n "$threads" ] || threads=$n
fi
[ -n "$threads" ] || threads=1
[[ "$threads" =~ ^[0-9]+$ ]] && [ "$threads" -ge 1 ] || { echo "run-cyclictest: bad --threads" >&2; exit 2; }

args=(-q -m -p "$priority" -i "$interval" -t "$threads" -D "$duration" -h "$histogram"
      --histfile=/dev/null --json="$out")
[ -n "$cpus" ] && args+=(-a "$cpus")

echo "run-cyclictest: cyclictest ${args[*]}" >&2
cyclictest "${args[@]}" > /dev/null
[ -s "$out" ] || { echo "run-cyclictest: cyclictest wrote no result" >&2; exit 1; }
