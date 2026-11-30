# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# 64-bit ARM Linux (AArch64), cross-compiled on an x86-64 Debian/Ubuntu host
# with the distribution's cross packages:
#
#   sudo apt install g++-aarch64-linux-gnu qemu-user
#   cmake -S . -B build-aarch64 -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/aarch64-linux-gnu.cmake
#   cmake --build build-aarch64 -j
#   ctest --test-dir build-aarch64 --output-on-failure
#
# See arm-linux-gnueabihf.cmake for the notes on the emulator, vendor SDKs and
# tuning. Secondary target: the first one is 32-bit ARM, the more restrictive
# case (D6 in docs/roadmap.md).

set(CMAKE_SYSTEM_NAME      Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

set(CMAKE_C_COMPILER   aarch64-linux-gnu-gcc)
set(CMAKE_CXX_COMPILER aarch64-linux-gnu-g++)

set(WEBHMI_SYSROOT /usr/aarch64-linux-gnu CACHE PATH "Target sysroot (also passed to qemu -L)")

set(CMAKE_FIND_ROOT_PATH "${WEBHMI_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

if(NOT DEFINED CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(WEBHMI_QEMU_AARCH64 qemu-aarch64)
    if(WEBHMI_QEMU_AARCH64)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${WEBHMI_QEMU_AARCH64};-L;${WEBHMI_SYSROOT}")
    endif()
endif()
