#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Static checks: clang-format, clang-tidy and cppcheck over the C++ sources.
# CI runs exactly this script, so a green run here is a green lint job there.
#
#   scripts/lint.sh          check only; non-zero exit on any finding
#   scripts/lint.sh --fix    apply clang-format in place, then check the rest
#
# Environment:
#   BUILD_DIR   build tree for the compilation database (default build-lint)
#   CLANG_FORMAT, CLANG_TIDY, CPPCHECK   override the tool executables

set -euo pipefail

cd "$(dirname "${BASH_SOURCE[0]}")/.."

fix=0
case "${1:-}" in
    "")     ;;
    --fix)  fix=1 ;;
    *)      echo "usage: $0 [--fix]" >&2; exit 2 ;;
esac

build_dir=${BUILD_DIR:-build-lint}
clang_format=${CLANG_FORMAT:-clang-format}
clang_tidy=${CLANG_TIDY:-clang-tidy}
cppcheck=${CPPCHECK:-cppcheck}

for tool in "$clang_format" "$clang_tidy" "$cppcheck" cmake; do
    command -v "$tool" >/dev/null || { echo "lint: '$tool' not found" >&2; exit 2; }
done

# Tracked and not-yet-added files alike, so it can be run before `git add`.
mapfile -t sources < <(git ls-files --cached --others --exclude-standard -- '*.h' '*.cpp' | sort -u)
if [ "${#sources[@]}" -eq 0 ]; then
    echo "lint: no C++ sources found" >&2
    exit 2
fi
mapfile -t translation_units < <(printf '%s\n' "${sources[@]}" | grep '\.cpp$' || true)

echo "== clang-format ($("$clang_format" --version | head -n1))"
if [ "$fix" -eq 1 ]; then
    "$clang_format" -i "${sources[@]}"
else
    "$clang_format" --dry-run --Werror "${sources[@]}"
fi

# clang-tidy and cppcheck both want the compilation database. Clang is used
# for it because clang-tidy understands its flags best.
echo "== configure ($build_dir)"
CC=clang CXX=clang++ cmake -S . -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null

echo "== clang-tidy ($("$clang_tidy" --version | sed -n 's/.*version //p' | head -n1))"
tidy_log=$(mktemp)
trap 'rm -f "$tidy_log"' EXIT
tidy_status=0
"$clang_tidy" -p "$build_dir" --quiet "${translation_units[@]}" >"$tidy_log" 2>&1 || tidy_status=$?
# "N warnings generated" counts diagnostics suppressed in system headers; it is
# noise, and hides the real findings.
grep -Ev '^[0-9]+ warnings? generated\.$' "$tidy_log" || true
# An unreadable .clang-tidy is reported as a message, after which clang-tidy
# checks nothing and still exits 0 (neither the exit code nor --verify-config
# is reliable for this). Looking like a pass while skipping the checks is the
# one failure a lint must not have, so treat the message as an error.
if grep -q 'Error parsing' "$tidy_log"; then
    echo "lint: clang-tidy could not read its configuration" >&2
    exit 1
fi
[ "$tidy_status" -eq 0 ] || exit "$tidy_status"

echo "== cppcheck ($("$cppcheck" --version))"
# Third-party code fetched into the build tree (GoogleTest) is not ours to
# check: it is neither analysed as a source nor reported through our includes.
"$cppcheck" --project="$build_dir/compile_commands.json" \
    -i "$build_dir" --suppress='*:*/_deps/*' \
    --library=googletest \
    --enable=warning,performance,portability \
    --inline-suppr --suppress=missingIncludeSystem \
    --error-exitcode=1 --quiet

echo "lint: ok"
