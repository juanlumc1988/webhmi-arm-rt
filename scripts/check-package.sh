#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# What an installation of webhmi-arm-rt holds, checked where it is installed and not where it was
# built (docs/adr/0009, section 5). It takes a build tree (a staging install, as an image builder
# makes it), a .tar.gz or a .deb, puts the files in a temporary root as `tar -C /` or dpkg would, and
# checks that:
#
#   * the files are those of tests/package/manifest.txt, plus the front end if its directory is
#     given, and nothing else (a file that is not there is the one that CPack leaves out of a
#     tarball when it is told to put it in /etc; one that is extra is an accident);
#   * no file can be written by its group or others, and only usr/bin has programs;
#   * the programs are for the architecture the package says, and a package's are stripped;
#   * `webhmid --version` and `--print-config` and `webhmi-passwd --help` run from there (under the
#     emulator for an ARM package), and print this version;
#   * each unit starts a program and reads a file that are installed;
#   * for a .deb: the control data says what the package is, the configuration is a conffile, and the
#     `Depends:` ask for at least what the programs need of the C library and libstdc++.
#
#   scripts/check-package.sh --arch ARCH --version V [--emulator CMD] [--web-dist DIR]
#                            (--build-dir DIR | --tarball FILE | --deb FILE)
#   scripts/check-package.sh --refuses-mongoose --build-dir DIR
#
#   ARCH is x86_64, armv7 or aarch64. CMD is the emulator with its arguments, one string
#   ("qemu-arm -L /usr/arm-linux-gnueabihf"); none for a program that runs here.
#   --refuses-mongoose: the build tree was configured with WEBHMI_WITH_MONGOOSE=ON and has to
#   refuse to install (docs/adr/0009).

set -euo pipefail

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
manifest="$repo/tests/package/manifest.txt"
cmake_cmd=${CMAKE:-cmake}   # the one that made the build tree, when a test calls this

arch="" version="" emulator="" web_dist="" build_dir="" tarball="" deb="" refuse_mongoose=0
while [ $# -gt 0 ]; do
    case "$1" in
        --arch)             arch=${2:?}; shift 2 ;;
        --version)          version=${2:?}; shift 2 ;;
        --emulator)         emulator=${2-}; shift 2 ;;
        --web-dist)         web_dist=${2:?}; shift 2 ;;
        --build-dir)        build_dir=${2:?}; shift 2 ;;
        --tarball)          tarball=${2:?}; shift 2 ;;
        --deb)              deb=${2:?}; shift 2 ;;
        --refuses-mongoose) refuse_mongoose=1; shift ;;
        *) echo "check-package: unknown argument '$1'" >&2; exit 2 ;;
    esac
done

failed=0
problem() { echo "check-package: $*" >&2; failed=1; }

stage=$(mktemp -d "${TMPDIR:-/tmp}/webhmi-package.XXXXXX")
cleanup() { rm -rf -- "$stage" 2>/dev/null || true; }
trap cleanup EXIT

# ---- A build that links Mongoose is never installed ---------------------------------------------

if [ "$refuse_mongoose" -eq 1 ]; then
    [ -n "$build_dir" ] || { echo "check-package: --refuses-mongoose needs --build-dir" >&2; exit 2; }
    if DESTDIR="$stage" "$cmake_cmd" --install "$build_dir" --prefix /usr >"$stage.out" 2>&1; then
        problem "a build with Mongoose was installed"
    elif ! grep -q "never installed or packaged" "$stage.out"; then
        problem "the install of a build with Mongoose failed, but not for that reason:"
        cat "$stage.out" >&2
    fi
    if [ -n "$(find "$stage" -type f)" ]; then
        problem "a build with Mongoose put files in the staging tree"
    fi
    rm -f -- "$stage.out" 2>/dev/null || true
    [ "$failed" -eq 0 ] && echo "check-package: ok (a build with Mongoose is refused)"
    exit "$failed"
fi

# ---- What is checked, and where it is --------------------------------------------------------------

[ -n "$arch" ] && [ -n "$version" ] || { echo "check-package: --arch and --version are required" >&2; exit 2; }
case "$arch" in
    x86_64)  machine="Advanced Micro Devices X86-64"; deb_arch=amd64 ;;
    armv7)   machine="ARM";                           deb_arch=armhf ;;
    aarch64) machine="AArch64";                       deb_arch=arm64 ;;
    *) echo "check-package: unknown architecture '$arch'" >&2; exit 2 ;;
esac
given=0
for what in "$build_dir" "$tarball" "$deb"; do [ -n "$what" ] && given=$((given + 1)); done
[ "$given" -eq 1 ] || { echo "check-package: give one of --build-dir, --tarball, --deb" >&2; exit 2; }

packaged=0   # a package, not a staging tree: its programs are stripped, and it has metadata
if [ -n "$build_dir" ]; then
    DESTDIR="$stage" "$cmake_cmd" --install "$build_dir" --prefix /usr >/dev/null
elif [ -n "$tarball" ]; then
    packaged=1
    # An archive that writes outside the root, or by an absolute path, is not a root file system.
    if tar -tzf "$tarball" | grep -E -q '^/|(^|/)\.\.(/|$)'; then
        problem "$tarball has an absolute path or a '..' in it"
    fi
    tar -C "$stage" -xzf "$tarball"
else
    packaged=1
    dpkg-deb -x "$deb" "$stage"
fi

# ---- The files, and nothing else ---------------------------------------------------------------------

actual=$(cd "$stage" && find . \( -type f -o -type l \) -printf '%P\n' | LC_ALL=C sort)
expected=$(
    { grep -v -e '^#' -e '^$' "$manifest"
      if [ -n "$web_dist" ]; then
          (cd "$web_dist" && find . -type f -printf 'usr/share/webhmi/web/%P\n')
      fi
    } | LC_ALL=C sort)
if [ "$actual" != "$expected" ]; then
    problem "what is installed is not what the manifest says ('<' is expected and missing, '>' is there and not expected):"
    diff <(printf '%s\n' "$expected") <(printf '%s\n' "$actual") >&2 || true
fi
[ -z "$(find "$stage" -type d -empty)" ] || problem "empty directories: $(cd "$stage" && find . -type d -empty | tr '\n' ' ')"
[ -z "$(find "$stage" -type f -perm /022)" ] || problem "writable by group or others: $(cd "$stage" && find . -type f -perm /022 | tr '\n' ' ')"
[ -z "$(cd "$stage" && find . -type f -perm /111 ! -path './usr/bin/*')" ] ||
    problem "a program outside usr/bin: $(cd "$stage" && find . -type f -perm /111 ! -path './usr/bin/*' | tr '\n' ' ')"
for program in webhmid webhmi-passwd; do
    [ -x "$stage/usr/bin/$program" ] || problem "usr/bin/$program is not executable"
done

# ---- The programs --------------------------------------------------------------------------------------

emu=()
if [ -n "$emulator" ]; then
    read -r -a emu <<<"$emulator"
fi
run() { "${emu[@]+"${emu[@]}"}" "$@"; }

for program in webhmid webhmi-passwd; do
    path="$stage/usr/bin/$program"
    [ -f "$path" ] || continue
    if ! readelf -h "$path" | grep -q "Machine:.*$machine"; then
        problem "$program is not a $arch program: $(readelf -h "$path" | grep 'Machine:')"
    fi
    if [ "$packaged" -eq 1 ] && readelf -S "$path" | grep -q ' \.symtab'; then
        problem "$program is not stripped"
    fi
done

if [ -x "$stage/usr/bin/webhmid" ]; then
    out=$(run "$stage/usr/bin/webhmid" --version 2>&1) || problem "webhmid --version failed: $out"
    if ! grep -E -q "^webhmid ${version//./\\.} \\(api v1, bridge [0-9]+\\.[0-9]+\\)\$" <<<"$out"; then
        problem "webhmid --version says '$out', not version $version"
    fi
    out=$(run "$stage/usr/bin/webhmid" --print-config --config "$stage/etc/webhmi/webhmi.json" 2>&1) ||
        problem "webhmid --print-config failed on the installed configuration: $out"
    grep -q '"static_dir": "/usr/share/webhmi/web"' <<<"$out" ||
        problem "the installed configuration does not point at the installed front end"
fi
if [ -x "$stage/usr/bin/webhmi-passwd" ]; then
    run "$stage/usr/bin/webhmi-passwd" --help >/dev/null 2>&1 || problem "webhmi-passwd --help failed"
fi

# ---- The units start what is installed ------------------------------------------------------------------

for unit in "$stage"/usr/lib/systemd/system/*.service; do
    [ -f "$unit" ] || continue
    line=$(grep -m1 '^ExecStart=' "$unit") || { problem "$(basename "$unit") has no ExecStart="; continue; }
    line=${line#ExecStart=}
    program=${line%% *}
    [ -x "$stage$program" ] || problem "$(basename "$unit") starts $program, which is not installed"
    if [[ "$line" =~ --config[[:space:]]+([^[:space:]]+) ]]; then
        [ -f "$stage${BASH_REMATCH[1]}" ] ||
            problem "$(basename "$unit") reads ${BASH_REMATCH[1]}, which is not installed"
    fi
done

# ---- A .deb ------------------------------------------------------------------------------------------------

if [ -n "$deb" ]; then
    field() { dpkg-deb -f "$deb" "$1" 2>/dev/null || true; }
    [ "$(field Package)" = "webhmi-arm-rt" ] || problem "Package is '$(field Package)'"
    [ "$(field Version)" = "$version" ] || problem "Version is '$(field Version)', not $version"
    [ "$(field Architecture)" = "$deb_arch" ] || problem "Architecture is '$(field Architecture)', not $deb_arch"
    [ -n "$(field Maintainer)" ] || problem "no Maintainer"
    dpkg-deb -I "$deb" conffiles 2>/dev/null | grep -q '^/etc/webhmi/webhmi\.json$' ||
        problem "/etc/webhmi/webhmi.json is not a conffile: dpkg would replace the administrator's"

    # The highest symbol version the programs use, which the package has to ask for.
    need_libc=""
    need_cxx=0
    for program in webhmid webhmi-passwd; do
        symbols=$(readelf --dyn-syms -W "$stage/usr/bin/$program")
        libc=$(grep -o -E 'GLIBC_[0-9]+(\.[0-9]+)+' <<<"$symbols" | sed 's/^GLIBC_//' | sort -V | tail -1 || true)
        need_libc=$(printf '%s\n%s\n' "$need_libc" "$libc" | sed '/^$/d' | sort -V | tail -1)
        cxx=$(grep -o -E 'GLIBCXX_3\.4\.[0-9]+' <<<"$symbols" | sed 's/^GLIBCXX_3\.4\.//' | sort -n | tail -1 || true)
        [ -z "$cxx" ] || [ "$cxx" -le "$need_cxx" ] || need_cxx=$cxx
    done
    # What libstdc++6 has to be, for each version of its symbols (from the Debian package's own
    # symbols file). A newer one than is here is a toolchain this script has to be taught.
    case "$need_cxx" in
        29)         need_cxx_pkg=11 ;;
        30)         need_cxx_pkg=12 ;;
        31)         need_cxx_pkg=13 ;;
        32)         need_cxx_pkg=13.1 ;;
        33)         need_cxx_pkg=14 ;;
        [0-9]|1[0-9]|2[0-8]) need_cxx_pkg=0 ;;
        *)          need_cxx_pkg=""; problem "GLIBCXX_3.4.$need_cxx is newer than the table of check-package.sh" ;;
    esac
    depends=$(field Depends)
    declared_libc=$(sed -n -E 's/.*libc6 \(>= ([0-9.]+)\).*/\1/p' <<<"$depends")
    declared_cxx=$(sed -n -E 's/.*libstdc\+\+6 \(>= ([0-9.]+)\).*/\1/p' <<<"$depends")
    at_least() { [ -n "$2" ] && [ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -1)" = "$2" ]; }
    at_least "$need_libc" "$declared_libc" ||
        problem "the programs need libc6 >= $need_libc and Depends says '${declared_libc:-nothing}' ($depends)"
    if [ -n "$need_cxx_pkg" ]; then
        at_least "$need_cxx_pkg" "$declared_cxx" ||
            problem "the programs need libstdc++6 >= $need_cxx_pkg and Depends says '${declared_cxx:-nothing}' ($depends)"
    fi
fi

if [ "$failed" -eq 0 ]; then
    echo "check-package: ok ($(printf '%s\n' "$actual" | wc -l) files, ${build_dir:+staging of $build_dir}${tarball}${deb}, $arch $version)"
fi
exit "$failed"
