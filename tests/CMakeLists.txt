# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.

# One ctest entry per test binary rather than gtest_discover_tests(): discovery
# runs the binary at build time, which cross builds can only do through an
# emulator. add_test() applies CMAKE_CROSSCOMPILING_EMULATOR by itself.

# The architecture the build is meant to produce, in the spelling the test
# uses. A native build on an ARM board reports armv7l or arm64, not what the
# compiler macros say, hence the normalisation.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)")
    set(WEBHMI_EXPECTED_ARCH aarch64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    set(WEBHMI_EXPECTED_ARCH arm)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    set(WEBHMI_EXPECTED_ARCH x86_64)
else()
    set(WEBHMI_EXPECTED_ARCH unknown)
endif()

add_executable(webhmi_unit_tests
    unit/test_bridge_contract.cpp
    unit/test_platform.cpp
    unit/test_seqlock.cpp
    unit/test_shm_region.cpp
    unit/test_spsc_ring.cpp
    unit/test_triple_buffer.cpp
    unit/test_version.cpp)
target_link_libraries(webhmi_unit_tests PRIVATE webhmi::core webhmi::bridge GTest::gtest_main)
target_include_directories(webhmi_unit_tests PRIVATE unit)
target_compile_definitions(webhmi_unit_tests PRIVATE
    WEBHMI_EXPECTED_VERSION="${PROJECT_VERSION}"
    WEBHMI_EXPECTED_ARCH="${WEBHMI_EXPECTED_ARCH}"
    WEBHMI_EXPECTED_POINTER_BYTES=${CMAKE_SIZEOF_VOID_P})
webhmi_configure(webhmi_unit_tests 17)
add_test(NAME webhmi_unit_tests COMMAND webhmi_unit_tests)
