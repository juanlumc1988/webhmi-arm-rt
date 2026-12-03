#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# systemd-analyze verify on every unit in deploy/systemd, each with the drop-ins of
# deploy/systemd/examples laid over it. CI runs exactly this script.
#
#   scripts/verify-units.sh
#
# It also scores each unit with `systemd-analyze security --offline` (systemd 254 or later; with an
# older one that step is skipped and says so) and fails when the exposure is above a threshold: a
# hardening directive taken out, or one that is ignored, shows up as a number going up.
#
# Environment:
#   SYSTEMD_ANALYZE      the executable (default systemd-analyze)
#   SECURITY_THRESHOLD   the exposure that may not be exceeded, 0-100 as `--threshold` takes it
#                        (default 20, which is 2.0 in what the tool prints; the units score 1.5)
#
# Why a script and not the command: `systemd-analyze verify` reports an unknown directive or a
# value out of range ("Nice priority out of range, ignoring") as a warning and exits 0, and
# a directive that is ignored is a limit that is not there. So any output at all is a failure
# here, and the exit status is not enough. The units are verified in a root of their own, in
# which the daemon is a stub, so that the check does not depend on what the machine has
# installed; the base targets are taken from the machine's systemd.

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

analyze=${SYSTEMD_ANALYZE:-systemd-analyze}
command -v "$analyze" >/dev/null || { echo "verify-units: '$analyze' not found" >&2; exit 2; }

threshold=${SECURITY_THRESHOLD:-20}
can_score=0
if "$analyze" security --help 2>&1 | grep -q -- '--offline'; then
    can_score=1
else
    echo "verify-units: this systemd-analyze cannot score a unit offline: the exposure is not checked"
fi

units=(deploy/systemd/*.service)
[ -e "${units[0]}" ] || { echo "verify-units: no unit in deploy/systemd" >&2; exit 2; }

# The base targets (sysinit.target, network.target, ...) the units order themselves after.
targets_dir=
for candidate in /usr/lib/systemd/system /lib/systemd/system; do
    if [ -e "$candidate/sysinit.target" ]; then
        targets_dir=$candidate
        break
    fi
done
[ -n "$targets_dir" ] || { echo "verify-units: no systemd base targets on this machine" >&2; exit 2; }

root=$(mktemp -d)
trap 'rm -rf "$root"' EXIT
system="$root/usr/lib/systemd/system"
mkdir -p "$system" "$root/usr/bin" "$root/etc/webhmi"
cp "$targets_dir"/*.target "$system/"
printf '#!/bin/sh\nexit 0\n' > "$root/usr/bin/webhmid"
chmod +x "$root/usr/bin/webhmid"
cp deploy/etc/webhmi.json "$root/etc/webhmi/"

failed=0
for unit in "${units[@]}"; do
    name=$(basename "$unit")
    cp "$unit" "$system/$name"
    mkdir -p "$system/$name.d"
    cp deploy/systemd/examples/*.conf "$system/$name.d/"

    # A unit is checked with its drop-ins, and then without: what it says alone is what a
    # board without them runs.
    output=$("$analyze" verify --root="$root" "$system/$name" 2>&1) && status=0 || status=$?
    output=${output//"$root"/}
    if [ "$status" -ne 0 ] || [ -n "$output" ]; then
        echo "verify-units: $name (with the drop-ins): FAILED (exit $status)" >&2
        echo "$output" | sed 's/^/    /' >&2
        failed=1
    fi
    rm -r "${system:?}/$name.d"
    output=$("$analyze" verify --root="$root" "$system/$name" 2>&1) && status=0 || status=$?
    output=${output//"$root"/}
    if [ "$status" -ne 0 ] || [ -n "$output" ]; then
        echo "verify-units: $name: FAILED (exit $status)" >&2
        echo "$output" | sed 's/^/    /' >&2
        failed=1
    else
        echo "verify-units: $name: ok"
    fi
    if [ "$can_score" -eq 1 ]; then
        output=$("$analyze" security --offline=true --threshold="$threshold" "$unit" 2>&1) \
            && status=0 || status=$?
        level=$(printf '%s\n' "$output" | grep 'Overall exposure level' | sed 's/.*: //')
        if [ "$status" -ne 0 ]; then
            echo "verify-units: $name: exposure above $threshold/100: ${level:-no level reported}" >&2
            printf '%s\n' "$output" | grep '^✗' | sed 's/^/    /' >&2 || true
            failed=1
        else
            echo "verify-units: $name: exposure ${level:-?}"
        fi
    fi
done
exit "$failed"
