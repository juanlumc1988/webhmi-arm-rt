#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# What a WebSocket connection costs (E5, docs/adr/0005): for each probe server given, N clients of
# webhmi-ws-load kept on it while it pushes 64 bytes ten times a second to each, and the memory,
# threads and CPU the server takes. Prints a Markdown table.
#
#   scripts/bench-ws.sh [options] PROBE...
#
#   PROBE is webhmi-bench-ws-httplib or webhmi-bench-ws-mongoose, optionally followed by @ and an
#   option for it, e.g.  build/webhmi-bench-ws-httplib@--heartbeat
#
#   --ws-load FILE      the webhmi-ws-load executable                    (default: next to the probe)
#   --clients LIST      numbers of connections, one run each             (default "1 8 16 64")
#   --seconds S         how long the clients stay; the CPU is measured over the last S-3  (default 10)
#   --server-cpus SET   taskset for the server                           (default 0-1 if 4+ CPUs)
#   --load-cpus SET     taskset for the clients                          (default 2-3 if 4+ CPUs)
#
# The probe given --max-websockets (cpp-httplib's pool grows up to the threads plus that) is given the
# number of clients of the run. The numbers are of this machine, with this build.

set -euo pipefail

ws_load=""
clients_list="1 8 16 64"
seconds=10
server_cpus=""
load_cpus=""
if [ "$(nproc)" -ge 4 ]; then
    server_cpus=0-1
    load_cpus=2-3
fi
while [ $# -gt 0 ]; do
    case "$1" in
        --ws-load)     ws_load=$2; shift 2 ;;
        --clients)     clients_list=$2; shift 2 ;;
        --seconds)     seconds=$2; shift 2 ;;
        --server-cpus) server_cpus=$2; shift 2 ;;
        --load-cpus)   load_cpus=$2; shift 2 ;;
        --help|-h)     sed -n '6,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        --*)           echo "bench-ws: unknown option '$1'" >&2; exit 2 ;;
        *)             break ;;
    esac
done
[ $# -gt 0 ] || { echo "bench-ws: no probe given" >&2; exit 2; }
[[ "$seconds" =~ ^[0-9]+$ ]] && [ "$seconds" -ge 5 ] || { echo "bench-ws: --seconds must be at least 5" >&2; exit 2; }
command -v taskset >/dev/null || { echo "bench-ws: taskset not found" >&2; exit 2; }

scratch=$(mktemp -d)
server_pid=""
cleanup() {
    [ -n "$server_pid" ] && kill "$server_pid" 2>/dev/null || true
    rm -rf "${scratch:?}"
}
trap cleanup EXIT

status_field() { awk -v k="$2:" '$1 == k { print $2 }' "/proc/$1/status"; }
# CPU time of a process in clock ticks: utime + stime, fields 14 and 15 of /proc/PID/stat, which
# are counted from after the name of the process, that may hold spaces.
cpu_ticks() { sed 's/^.*) //' "/proc/$1/stat" | awk '{ print $12 + $13 }'; }
ticks_per_s=$(getconf CLK_TCK)

printf '| probe | clients | connected | idle RSS KiB | RSS KiB | KiB per client | threads | server CPU %% (of one CPU) | messages/s |\n'
printf '|---|---|---|---|---|---|---|---|---|\n'

for spec in "$@"; do
    exe=${spec%%@*}
    extra=()
    label=$(basename "$exe")
    if [[ "$spec" == *@* ]]; then
        extra=("${spec#*@}")
        label="$label+${spec#*@}"
        label=${label//--/}
    fi
    label=${label#webhmi-bench-}
    [ -x "$exe" ] || { echo "bench-ws: '$exe' is not an executable" >&2; exit 2; }
    load=${ws_load:-$(dirname "$exe")/webhmi-ws-load}
    [ -x "$load" ] || { echo "bench-ws: '$load' is not an executable (--ws-load)" >&2; exit 2; }

    for n in $clients_list; do
        prefix=()
        [ -n "$server_cpus" ] && prefix=(taskset -c "$server_cpus")
        flags=("${extra[@]}")
        # cpp-httplib's probe takes the number of connections it has to hold; Mongoose's does not.
        if [[ "$label" == ws-httplib* ]]; then
            flags+=(--max-websockets "$n")
        fi
        : > "$scratch/out"
        "${prefix[@]}" "$exe" --port 0 "${flags[@]}" > "$scratch/out" 2>/dev/null &
        server_pid=$!
        port=""
        for _ in $(seq 1 100); do
            sleep 0.05
            port=$(sed -n 's/.*listening on 127.0.0.1:\([0-9]*\)$/\1/p' "$scratch/out")
            [ -n "$port" ] && break
            kill -0 "$server_pid" 2>/dev/null || break
        done
        [ -n "$port" ] || { echo "bench-ws: $label did not start" >&2; exit 1; }
        sleep 0.3
        idle_rss=$(status_field "$server_pid" VmRSS)

        load_prefix=()
        [ -n "$load_cpus" ] && load_prefix=(taskset -c "$load_cpus")
        "${load_prefix[@]}" "$load" --url "ws://127.0.0.1:$port/ws" --clients "$n" --seconds "$seconds" \
            --ramp-ms 500 > "$scratch/load.json" 2>/dev/null &
        load_pid=$!
        sleep 3   # connected, and past the ramp
        window=$((seconds - 3))
        t0=$(cpu_ticks "$server_pid")
        start=$(date +%s.%N)
        sleep $((window - 1))
        rss=$(status_field "$server_pid" VmRSS)
        threads=$(status_field "$server_pid" Threads)
        t1=$(cpu_ticks "$server_pid")
        end=$(date +%s.%N)
        wait "$load_pid" 2>/dev/null || true
        cpu=$(awk -v a="$t0" -v b="$t1" -v s="$start" -v e="$end" -v hz="$ticks_per_s" \
            'BEGIN { printf "%.1f", (b - a) / hz / (e - s) * 100 }')
        connected=$(sed -n 's/.*"connected":\([0-9]*\).*/\1/p' "$scratch/load.json")
        rate=$(sed -n 's/.*"messages_per_s":\([0-9.]*\).*/\1/p' "$scratch/load.json")
        per=$(awk -v r="$rss" -v i="$idle_rss" -v n="$n" 'BEGIN { printf "%.1f", (r - i) / n }')
        printf '| %s | %s | %s | %s | %s | %s | %s | %s | %s |\n' "$label" "$n" "${connected:-0}" "$idle_rss" \
            "$rss" "$per" "$threads" "$cpu" "${rate:-0}"
        kill -TERM "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
        server_pid=""
    done
done
