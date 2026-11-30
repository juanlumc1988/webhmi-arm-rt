#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Prepares a Claude Code cloud session so it can build, test and lint the
# project, including the ARM cross builds under qemu-user: compilers, CMake,
# the cross toolchains, the emulator and the static-analysis tools. Idempotent:
# when everything is already installed it makes no apt call at all. It does
# nothing outside cloud sessions.
set -euo pipefail

if [ "${CLAUDE_CODE_REMOTE:-}" != "true" ]; then
  exit 0
fi

packages=(
  git cmake ninja-build g++ clang
  clang-format clang-tidy cppcheck
  g++-arm-linux-gnueabihf g++-aarch64-linux-gnu qemu-user
)

sudo_cmd=()
if [ "$(id -u)" -ne 0 ]; then
  sudo_cmd=(sudo)
fi

is_installed() {
  dpkg-query -W -f='${Status}' "$1" 2>/dev/null | grep -q "install ok installed"
}

install_missing() {
  local missing=()
  local package
  for package in "$@"; do
    if ! is_installed "$package"; then
      missing+=("$package")
    fi
  done
  if [ "${#missing[@]}" -gt 0 ]; then
    "${sudo_cmd[@]}" apt-get update -q
    DEBIAN_FRONTEND=noninteractive "${sudo_cmd[@]}" apt-get install -y -q --no-install-recommends "${missing[@]}"
  fi
}

install_missing "${packages[@]}"

# The runtime clang links for -fsanitize=thread is a separate package named
# after clang's major version, and only a recommended one, which
# --no-install-recommends skips. Derive it rather than hard-code a version.
clang_major=$(clang --version | sed -n 's/.*version \([0-9][0-9]*\)\..*/\1/p' | head -n1)
if [ -n "$clang_major" ]; then
  install_missing "libclang-rt-${clang_major}-dev"
fi
