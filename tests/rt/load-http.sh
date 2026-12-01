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
# The exit status is wrk's, and 1 if more than 1% of what it asked came back as a socket error or as
# an answer that was not 2xx or 3xx: a load that the server could not take is not a load that was
# applied. A few errors are not that: a client that reconnects at once after the server closed a
# kept-alive connection can find its place still taken, when the server holds exactly as many
# connections as it admits.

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
# Errors as a share of the requests: "Socket errors: connect 0, read 10, write 0, timeout 0" and
# "Non-2xx or 3xx responses: 5" over "1234567 requests in 30.00s".
read -r requests errors < <(awk '
    / requests in / { requests = $1 }
    /Socket errors:/ { gsub(/[^0-9 ]/, " "); for (i = 1; i <= NF; i++) errors += $i }
    /Non-2xx or 3xx/ { errors += $NF }
    END { print requests + 0, errors + 0 }' "$tmp")
if [ "$errors" -gt 0 ]; then
    if [ "$requests" -eq 0 ] || [ $((errors * 100)) -gt "$requests" ]; then
        echo "load-http: the server did not take the load: $errors errors in $requests requests" >&2
        exit 1
    fi
    echo "load-http: $errors errors in $requests requests (under 1%): the load was applied" >&2
fi
