# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# 32-bit ARM Linux (armv7-a, hard float), cross-compiled on an x86-64
# Debian/Ubuntu host with the distribution's cross packages:
#
#   sudo apt install g++-arm-linux-gnueabihf qemu-user
#   cmake -S . -B build-armv7 -G Ninja \
#         -DCMAKE_TOOLCHAIN_FILE=cmake/toolchains/arm-linux-gnueabihf.cmake
#   cmake --build build-armv7 -j
#   ctest --test-dir build-armv7 --output-on-failure
#
# When qemu-arm is installed it is registered as CMAKE_CROSSCOMPILING_EMULATOR,
# which is what lets ctest run the unit tests on the host. Without it the build
# still works and the tests are built but cannot be run.
#
# Not for a vendor SDK (Yocto, Buildroot): those ship their own toolchain file
# and sysroot. Point -DWEBHMI_SYSROOT at one, or use the SDK's file directly.
#
# The compiler defaults of Debian's armhf are armv7-a with VFPv3-D16. Tune for
# the real SoC with CMAKE_CXX_FLAGS (for example -mcpu=cortex-a9 -mfpu=neon)
# once the hardware is known (D6 in docs/roadmap.md).

set(CMAKE_SYSTEM_NAME      Linux)
set(CMAKE_SYSTEM_PROCESSOR arm)

set(CMAKE_C_COMPILER   arm-linux-gnueabihf-gcc)
set(CMAKE_CXX_COMPILER arm-linux-gnueabihf-g++)

set(WEBHMI_SYSROOT /usr/arm-linux-gnueabihf CACHE PATH "Target sysroot (also passed to qemu -L)")

# Look for libraries and headers in the target sysroot, but for programs
# (git, cmake helpers, ...) on the host.
set(CMAKE_FIND_ROOT_PATH "${WEBHMI_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)

# A user-supplied -DCMAKE_CROSSCOMPILING_EMULATOR wins.
if(NOT DEFINED CMAKE_CROSSCOMPILING_EMULATOR)
    find_program(WEBHMI_QEMU_ARM qemu-arm)
    if(WEBHMI_QEMU_ARM)
        set(CMAKE_CROSSCOMPILING_EMULATOR "${WEBHMI_QEMU_ARM};-L;${WEBHMI_SYSROOT}")
    endif()
endif()

# GCC 13 notes, once per translation unit, that the way std::vector and friends
# are passed changed in GCC 7.1. It only matters when linking against code built
# with an older GCC, which this project never does.
set(CMAKE_CXX_FLAGS_INIT "-Wno-psabi")
