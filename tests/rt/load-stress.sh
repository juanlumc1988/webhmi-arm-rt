#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Background load on the machine (E7.2): stress-ng with a profile of how much, so that the same
# stress is applied to the run without the web side and to the run with it.
#
#   tests/rt/load-stress.sh --profile none|light|medium|heavy [--duration S] [--cpus SET]
#
#   none     nothing (the script exits at once)
#   light    1 CPU worker, 1 memory worker of 64 MiB
#   medium   2 CPU workers, 1 memory worker of 128 MiB, 1 I/O worker
#   heavy    4 CPU workers, 2 memory workers of 256 MiB, 2 I/O workers, 2 context-switch workers
#
# --cpus pins the workers (taskset): they belong on the CPUs of the web side and the rest of the
# system, never on the ones that the real-time side is isolated on.

set -euo pipefail

profile=""
duration=60
cpus=""
while [ $# -gt 0 ]; do
    case "$1" in
        --profile)  profile=$2; shift 2 ;;
        --duration) duration=$2; shift 2 ;;
        --cpus)     cpus=$2; shift 2 ;;
        --help|-h)  sed -n '6,/^set -euo/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
        *)          echo "load-stress: unknown option '$1'" >&2; exit 2 ;;
    esac
done
[[ "$duration" =~ ^[1-9][0-9]*$ ]] || { echo "load-stress: --duration must be a positive whole number" >&2; exit 2; }
case "$profile" in
    none)   exit 0 ;;
    light)  workers=(--cpu 1 --vm 1 --vm-bytes 64M) ;;
    medium) workers=(--cpu 2 --vm 1 --vm-bytes 128M --io 1) ;;
    heavy)  workers=(--cpu 4 --vm 2 --vm-bytes 256M --io 2 --switch 2) ;;
    *)      echo "load-stress: --profile is none, light, medium or heavy" >&2; exit 2 ;;
esac
command -v stress-ng >/dev/null || { echo "load-stress: stress-ng not found" >&2; exit 2; }

prefix=()
[ -n "$cpus" ] && prefix=(taskset -c "$cpus")
exec "${prefix[@]}" stress-ng "${workers[@]}" --timeout "${duration}s" --quiet
