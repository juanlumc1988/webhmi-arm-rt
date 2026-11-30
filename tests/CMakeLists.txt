# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.

# One ctest entry per test binary rather than gtest_discover_tests(): discovery
# runs the binary at build time, which cross builds can only do through an
# emulator. add_test() applies CMAKE_CROSSCOMPILING_EMULATOR by itself.
add_executable(webhmi_unit_tests
    unit/test_version.cpp)
target_link_libraries(webhmi_unit_tests PRIVATE webhmi::core GTest::gtest_main)
target_compile_definitions(webhmi_unit_tests PRIVATE WEBHMI_EXPECTED_VERSION="${PROJECT_VERSION}")
webhmi_configure(webhmi_unit_tests 17)
add_test(NAME webhmi_unit_tests COMMAND webhmi_unit_tests)
