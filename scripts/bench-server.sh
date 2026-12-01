#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The measurements of the server spike (E5.2, docs/adr/0005): for each executable given -- the
# minimal application behind one adapter, built by CMake as webhmi-bench-<adapter> -- its size, the
# memory and threads it takes idle, with idle connections, and under load, and the latency it
# answers with, from wrk. Prints a Markdown table, and with --json FILE one JSON object per line.
#
#   scripts/bench-server.sh [options] EXECUTABLE...
#
#   --threads N         serving threads asked of each adapter          (default 2)
#   --connections LIST  wrk connections, one run each, e.g. "1 8 32"  (default "1 8 32")
#   --duration S        seconds per wrk run                            (default 5)
#   --path PATH         what wrk asks for                              (default /status)
#   --idle N            idle keep-alive connections held at the end     (default 32)
#   --server-cpus SET   taskset for the server, e.g. 0-1               (default 0-1 if 4+ CPUs)
#   --load-cpus SET     taskset for wrk, e.g. 2-3                      (default 2-3 if 4+ CPUs)
#   --json FILE         also write the raw numbers, a JSON object per line
#
# The executables are measured as they are built, so build them the way the product is: -DCMAKE_
# BUILD_TYPE=RelWithDebInfo or MinSizeRel. Size is reported unstripped and stripped (strip, on a
# copy). Needs wrk, awk, taskset and bash with /dev/tcp. The numbers are of this machine, the
# executables of its architecture: a cross-built one cannot be run here, only measured for size.

set -euo pipefail

threads=2
connections="1 8 32"
duration=5
path=/status
idle=32
server_cpus=""
load_cpus=""
json_out=""
if [ "$(nproc)" -ge 4 ]; then
    server_cpus=0-1
    load_cpus=2-3
fi

while [ $# -gt 0 ]; do
    case "$1" in
        --threads)     threads=$2; shift 2 ;;
        --connections) connections=$2; shift 2 ;;
        --duration)    duration=$2; shift 2 ;;
        --path)        path=$2; shift 2 ;;
        --idle)        idle=$2; shift 2 ;;
        --server-cpus) server_cpus=$2; shift 2 ;;
        --load-cpus)   load_cpus=$2; shift 2 ;;
        --json)        json_out=$2; shift 2 ;;
        --help|-h)     sed -n '6,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        --*)           echo "bench-server: unknown option '$1'" >&2; exit 2 ;;
        *)             break ;;
    esac
done
[ $# -gt 0 ] || { echo "bench-server: no executable given" >&2; exit 2; }
for tool in wrk awk taskset strip size; do
    command -v "$tool" >/dev/null || { echo "bench-server: '$tool' not found" >&2; exit 2; }
done

scratch=$(mktemp -d)
server_pid=""
cleanup() {
    [ -n "$server_pid" ] && kill "$server_pid" 2>/dev/null || true
    rm -rf "${scratch:?}"
}
trap cleanup EXIT

[ -n "$json_out" ] && : > "$json_out"

# "123.45us", "1.2ms", "3s" -> microseconds
to_us() {
    awk -v v="$1" 'BEGIN {
        n = v + 0
        if (v ~ /ms$/) n *= 1000; else if (v ~ /us$/) n *= 1; else if (v ~ /ns$/) n /= 1000;
        else if (v ~ /s$/) n *= 1000000;
        printf "%.0f", n }'
}

status_field() { awk -v k="$2:" '$1 == k { print $2 }' "/proc/$1/status"; }

emit() {  # name value ... as one JSON object on stdout
    local out="{" sep=""
    while [ $# -gt 1 ]; do
        if [[ "$2" =~ ^-?[0-9]+(\.[0-9]+)?$ ]]; then out+="$sep\"$1\":$2"; else out+="$sep\"$1\":\"$2\""; fi
        sep=","
        shift 2
    done
    echo "$out}"
}

printf '| adapter | stripped KiB | size KiB | idle RSS KiB | idle threads | RSS +%s idle conns KiB | threads +%s | conns | req/s | p50 us | p99 us | max us | errors | peak RSS KiB | threads under load |\n' \
    "$idle" "$idle"
printf '|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n'

for exe in "$@"; do
    [ -x "$exe" ] || { echo "bench-server: '$exe' is not an executable" >&2; exit 2; }
    name=$(basename "$exe")
    name=${name#webhmi-bench-}

    size_bytes=$(stat -c %s "$exe")
    cp "$exe" "$scratch/stripped"
    strip -s "$scratch/stripped" 2>/dev/null || true
    stripped_bytes=$(stat -c %s "$scratch/stripped")
    read -r text data bss _ < <(size "$scratch/stripped" | awk 'NR == 2 { print $1, $2, $3 }')

    prefix=()
    [ -n "$server_cpus" ] && prefix=(taskset -c "$server_cpus")
    : > "$scratch/out"
    "${prefix[@]}" "$exe" --port 0 --threads "$threads" --max-connections 256 --idle-ms 30000 > "$scratch/out" &
    server_pid=$!
    port=""
    for _ in $(seq 1 100); do
        sleep 0.05
        port=$(sed -n 's/.*listening on 127.0.0.1:\([0-9]*\)$/\1/p' "$scratch/out")
        [ -n "$port" ] && break
        kill -0 "$server_pid" 2>/dev/null || break
    done
    [ -n "$port" ] || { echo "bench-server: $name did not start" >&2; exit 1; }
    sleep 0.3   # let it settle

    idle_rss=$(status_field "$server_pid" VmRSS)
    idle_threads=$(status_field "$server_pid" Threads)

    # The baseline has no server: its size and what it takes idle are the figures to subtract.
    if [ "$port" = 0 ]; then
        printf '| %s | %s | %s | %s | %s | - | - | - | - | - | - | - | - | - | - |\n' \
            "$name" "$((stripped_bytes / 1024))" "$((size_bytes / 1024))" "$idle_rss" "$idle_threads"
        if [ -n "$json_out" ]; then
            emit adapter "$name" size_bytes "$size_bytes" stripped_bytes "$stripped_bytes" \
                text "$text" data "$data" bss "$bss" idle_rss_kib "$idle_rss" \
                idle_threads "$idle_threads" >> "$json_out"
        fi
        kill -TERM "$server_pid" 2>/dev/null || true
        wait "$server_pid" 2>/dev/null || true
        server_pid=""
        continue
    fi

    # Idle keep-alive connections, held while the server is measured again: what a client that
    # says nothing costs.
    fds=()
    base=$(status_field "$server_pid" VmRSS)
    base_threads=$idle_threads
    held=0
    for _ in $(seq 1 "$idle"); do
        if exec {fd}<>"/dev/tcp/127.0.0.1/$port" 2>/dev/null; then
            fds+=("$fd")
            held=$((held + 1))
        fi
    done
    sleep 0.5
    conn_rss=$(( $(status_field "$server_pid" VmRSS) - base ))
    conn_threads=$(( $(status_field "$server_pid" Threads) - base_threads ))
    for fd in "${fds[@]:-}"; do [ -n "$fd" ] && exec {fd}>&- || true; done
    sleep 0.3

    wrk_prefix=()
    [ -n "$load_cpus" ] && wrk_prefix=(taskset -c "$load_cpus")
    for c in $connections; do
        t=$(( c < 2 ? 1 : 2 ))
        "${wrk_prefix[@]}" wrk -t"$t" -c"$c" -d"${duration}s" --latency "http://127.0.0.1:$port$path" \
            > "$scratch/wrk" 2>&1 || true
        rps=$(awk '/^Requests\/sec:/ { print $2 }' "$scratch/wrk")
        p50=$(to_us "$(awk '$1 == "50%" { print $2 }' "$scratch/wrk")")
        p99=$(to_us "$(awk '$1 == "99%" { print $2 }' "$scratch/wrk")")
        max=$(to_us "$(awk '$1 == "Latency" && $2 ~ /[0-9]/ { print $4; exit }' "$scratch/wrk")")
        errors=$(awk '/Socket errors:/ { gsub(/[^0-9 ]/, " "); for (i = 1; i <= NF; i++) n += $i }
                      /Non-2xx/ { n += $NF }
                      END { print n + 0 }' "$scratch/wrk")
        peak_rss=$(status_field "$server_pid" VmHWM)
        load_threads=$(status_field "$server_pid" Threads)
        printf '| %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s | %s |\n' \
            "$name" "$((stripped_bytes / 1024))" "$((size_bytes / 1024))" "$idle_rss" "$idle_threads" \
            "$conn_rss" "$conn_threads" "$c" "${rps:-0}" "${p50:-0}" "${p99:-0}" "${max:-0}" "${errors:-0}" \
            "$peak_rss" "$load_threads"
        if [ -n "$json_out" ]; then
            emit adapter "$name" size_bytes "$size_bytes" stripped_bytes "$stripped_bytes" \
                text "$text" data "$data" bss "$bss" threads_asked "$threads" \
                idle_rss_kib "$idle_rss" idle_threads "$idle_threads" idle_conns_held "$held" \
                idle_conns_rss_kib "$conn_rss" idle_conns_threads "$conn_threads" \
                wrk_connections "$c" wrk_seconds "$duration" path "$path" requests_per_s "${rps:-0}" \
                p50_us "${p50:-0}" p99_us "${p99:-0}" max_us "${max:-0}" errors "${errors:-0}" \
                peak_rss_kib "$peak_rss" threads_under_load "$load_threads" >> "$json_out"
        fi
    done

    kill -TERM "$server_pid" 2>/dev/null || true
    wait "$server_pid" 2>/dev/null || true
    server_pid=""
done
