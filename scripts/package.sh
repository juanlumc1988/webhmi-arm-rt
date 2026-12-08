#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# The packages of a release for one architecture (docs/adr/0009, section 5): configures for the prefix
# /usr, builds the daemon and webhmi-passwd, makes the .tar.gz and the .deb with CPack, and checks both
# with scripts/check-package.sh, the way they will be used (unpacked into a root file system, and run from
# there, under qemu-user for ARM). The release workflow runs this for armv7 and aarch64.
#
#   scripts/package.sh --arch armv7|aarch64|x86_64 --web-dist web/dist --out DIR [--build-dir DIR]
#
# Needs, for ARM, the cross toolchain and qemu-user of the CI (docs: README, "Building"). The front end
# is the directory that `npm run package` makes in web/.

set -euo pipefail

repo=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
arch="" web_dist="" out="" build_dir=""
while [ $# -gt 0 ]; do
    case "$1" in
        --arch)      arch=${2:?}; shift 2 ;;
        --web-dist)  web_dist=${2:?}; shift 2 ;;
        --out)       out=${2:?}; shift 2 ;;
        --build-dir) build_dir=${2:?}; shift 2 ;;
        *) echo "package: unknown argument '$1'" >&2; exit 2 ;;
    esac
done
[ -n "$arch" ] && [ -n "$web_dist" ] && [ -n "$out" ] ||
    { echo "usage: package.sh --arch ARCH --web-dist DIR --out DIR [--build-dir DIR]" >&2; exit 2; }
[ -f "$web_dist/index.html" ] || { echo "package: $web_dist has no index.html (npm run package, in web/)" >&2; exit 2; }

toolchain=() emulator=""
case "$arch" in
    x86_64)  ;;
    armv7)   toolchain=(-DCMAKE_TOOLCHAIN_FILE="$repo/cmake/toolchains/arm-linux-gnueabihf.cmake")
             emulator="qemu-arm -L /usr/arm-linux-gnueabihf" ;;
    aarch64) toolchain=(-DCMAKE_TOOLCHAIN_FILE="$repo/cmake/toolchains/aarch64-linux-gnu.cmake")
             emulator="qemu-aarch64 -L /usr/aarch64-linux-gnu" ;;
    *) echo "package: unknown architecture '$arch'" >&2; exit 2 ;;
esac
build=${build_dir:-$repo/build-package-$arch}
version=$("$repo/scripts/release-version.sh")
web_dist=$(cd "$web_dist" && pwd)
mkdir -p "$out"
out=$(cd "$out" && pwd)

cmake -S "$repo" -B "$build" -G Ninja "${toolchain[@]+"${toolchain[@]}"}" \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo -DCMAKE_INSTALL_PREFIX=/usr \
      -DWEBHMI_BUILD_TESTS=OFF -DWEBHMI_WERROR=ON -DWEBHMI_WEB_DIST="$web_dist"
cmake --build "$build" --target webhmid webhmi-passwd -j
# CPack works, and leaves its tree, in the directory it is given: the one of the build, so that what is in
# $out is the two packages and nothing else (the checksums of a release are of everything in it).
work="$build/cpack"
(cd "$build" && cpack -G "TGZ;DEB" -B "$work")

case "$arch" in
    x86_64)  deb_arch=amd64 ;;
    armv7)   deb_arch=armhf ;;
    aarch64) deb_arch=arm64 ;;
esac
tarball="$out/webhmi-arm-rt-$version-$arch.tar.gz"
deb="$out/webhmi-arm-rt_${version}_$deb_arch.deb"
for file in "$tarball" "$deb"; do
    made="$work/$(basename "$file")"
    [ -f "$made" ] || { echo "package: CPack did not make $made" >&2; exit 1; }
    cp -- "$made" "$file"
done
"$repo/scripts/check-package.sh" --arch "$arch" --version "$version" --emulator "$emulator" --web-dist "$web_dist" --tarball "$tarball"
"$repo/scripts/check-package.sh" --arch "$arch" --version "$version" --emulator "$emulator" --web-dist "$web_dist" --deb "$deb"
echo "package: $tarball"
echo "package: $deb"
