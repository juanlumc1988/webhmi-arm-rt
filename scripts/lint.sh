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
#   LINT_JOBS   clang-tidy processes at once (default: the number of CPUs)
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
# The Mongoose adapter of the server spike (opt-in, GPL or commercial) is checked as the rest is,
# which needs its header: it is fetched here, as for the build, and never shipped.
CC=clang CXX=clang++ cmake -S . -B "$build_dir" -G Ninja \
    -DCMAKE_BUILD_TYPE=Debug \
    -DWEBHMI_WITH_MONGOOSE=ON \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON >/dev/null

echo "== clang-tidy ($("$clang_tidy" --version | sed -n 's/.*version //p' | head -n1))"
# One clang-tidy per translation unit, several at once: with the third-party
# headers in the picture, a file takes tens of seconds and the whole run
# minutes, one after another. Each writes its own log, so output is not mixed.
jobs=${LINT_JOBS:-$(nproc 2>/dev/null || echo 2)}
tidy_dir=$(mktemp -d)
trap 'rm -rf "$tidy_dir"' EXIT
export clang_tidy build_dir tidy_dir
printf '%s\0' "${translation_units[@]}" | xargs -0 -P "$jobs" -I{} sh -c '
    log="$tidy_dir/$(printf "%s" "$1" | tr "/" "_").log"
    "$clang_tidy" -p "$build_dir" --quiet "$1" >"$log" 2>&1 || echo "$1" >>"$tidy_dir/failed"
' sh {}
# "N warnings generated" counts diagnostics suppressed in system headers; it is
# noise, and hides the real findings.
cat "$tidy_dir"/*.log | grep -Ev '^[0-9]+ warnings? generated\.$' || true
# An unreadable .clang-tidy is reported as a message, after which clang-tidy
# checks nothing and still exits 0 (neither the exit code nor --verify-config
# is reliable for this). Looking like a pass while skipping the checks is the
# one failure a lint must not have, so treat the message as an error.
# (grep reads the files itself: through a pipe, `grep -q` ends the pipeline at
# its first match, `cat` is killed by SIGPIPE, and under pipefail the whole
# condition reads as false, which let a broken configuration pass.)
if grep -qs 'Error parsing' "$tidy_dir"/*.log; then
    echo "lint: clang-tidy could not read its configuration" >&2
    exit 1
fi
if [ -s "$tidy_dir/failed" ]; then
    echo "lint: clang-tidy found problems in: $(sort "$tidy_dir/failed" | tr '\n' ' ')" >&2
    exit 1
fi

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
