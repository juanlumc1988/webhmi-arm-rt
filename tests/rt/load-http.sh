#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# HTTP load on the web side (E7.2): wrk, with the connections, threads and CPUs given.
#
#   tests/rt/load-http.sh --url URL [options]
#
#   --url URL          what to ask for, e.g. http://127.0.0.1:8080/api/v1/status (required)
#   --connections N    keep-alive connections                           (default 8)
#   --threads N        wrk threads                                      (default 2)
#   --duration S       seconds                                          (default 30)
#   --cpus SET         taskset for wrk, e.g. 0-1                        (default: not pinned)
#   --out FILE         also keep wrk's output here
#
# The exit status is wrk's, and 1 if it saw socket errors or answers that were not 2xx or 3xx: a load
# that the server could not take is not a load that was applied.

set -euo pipefail

url=""
connections=8
threads=2
duration=30
cpus=""
out=""
while [ $# -gt 0 ]; do
    case "$1" in
        --url)         url=$2; shift 2 ;;
        --connections) connections=$2; shift 2 ;;
        --threads)     threads=$2; shift 2 ;;
        --duration)    duration=$2; shift 2 ;;
        --cpus)        cpus=$2; shift 2 ;;
        --out)         out=$2; shift 2 ;;
        --help|-h)     sed -n '6,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        *)             echo "load-http: unknown option '$1'" >&2; exit 2 ;;
    esac
done
[ -n "$url" ] || { echo "load-http: --url is needed" >&2; exit 2; }
command -v wrk >/dev/null || { echo "load-http: wrk not found" >&2; exit 2; }
for pair in "connections:$connections" "threads:$threads" "duration:$duration"; do
    [[ "${pair#*:}" =~ ^[1-9][0-9]*$ ]] || { echo "load-http: --${pair%%:*} must be a positive whole number" >&2; exit 2; }
done
[ "$threads" -le "$connections" ] || { echo "load-http: wrk needs at least as many connections as threads" >&2; exit 2; }

prefix=()
[ -n "$cpus" ] && prefix=(taskset -c "$cpus")
tmp=$(mktemp)
trap 'rm -f "$tmp"' EXIT
status=0
"${prefix[@]}" wrk -t"$threads" -c"$connections" -d"${duration}s" --latency "$url" > "$tmp" 2>&1 || status=$?
cat "$tmp"
[ -n "$out" ] && cp "$tmp" "$out"
[ "$status" -eq 0 ] || exit "$status"
if grep -q -E 'Socket errors:|Non-2xx or 3xx' "$tmp"; then
    echo "load-http: the server did not take all of the load (errors above)" >&2
    exit 1
fi
