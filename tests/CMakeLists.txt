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

# The tests of what does not need the HTTP server library, built whatever WEBHMI_BUILD_SERVER
# says: the bridge, the simulator, the configuration, the platform layer, the systemd units of
# deploy/ against the profiles, and our own HTTP vocabulary, router and front-end table, none of
# which includes the library.
add_executable(webhmi_unit_tests
    unit/test_audit_log.cpp
    unit/test_bridge_contract.cpp
    unit/test_command_channel.cpp
    unit/test_config.cpp
    unit/test_config_layers.cpp
    unit/test_config_profiles.cpp
    unit/test_config_schema.cpp
    unit/test_config_strict_json.cpp
    unit/test_deploy_units.cpp
    unit/test_http_fake_server.cpp
    unit/test_http_cookie.cpp
    unit/test_http_guard.cpp
    unit/test_net_address.cpp
    unit/test_http_router.cpp
    unit/test_http_types.cpp
    unit/test_interfaces.cpp
    unit/test_latency_stats.cpp
    unit/test_licences.cpp
    unit/test_openapi_validator.cpp
    unit/test_os_resources.cpp
    unit/test_platform.cpp
    unit/test_rt_eval.cpp
    unit/test_rt_sim.cpp
    unit/test_security_credentials.cpp
    unit/test_security_login.cpp
    unit/test_security_crypto.cpp
    unit/test_seqlock.cpp
    unit/test_shm_region.cpp
    unit/test_spsc_ring.cpp
    unit/test_static_loader.cpp
    unit/test_static_site.cpp
    unit/test_telemetry_hub.cpp
    unit/test_telemetry_pump.cpp
    unit/test_telemetry_protocol.cpp
    unit/test_triple_buffer.cpp
    unit/test_version.cpp
    unit/test_ws_support.cpp)
target_link_libraries(webhmi_unit_tests PRIVATE webhmi::core webhmi::audit webhmi::bridge webhmi::http webhmi::security webhmi::passwd webhmi::telemetry webhmi::config webhmi::platform webhmi::rt_sim
    webhmi::rt_eval nlohmann_json::nlohmann_json GTest::gtest_main)
# src/config: the strict reader and the merge are tested on their own, through
# the private header they have.
target_include_directories(webhmi_unit_tests PRIVATE unit ${PROJECT_SOURCE_DIR}/src/config)
# Tests that measure the kernel (page faults) mean nothing when a user-mode
# emulator is running the binary: they would count the emulator's own.
if(CMAKE_CROSSCOMPILING_EMULATOR)
    target_compile_definitions(webhmi_unit_tests PRIVATE WEBHMI_EMULATED=1)
endif()
target_compile_definitions(webhmi_unit_tests PRIVATE
    WEBHMI_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    WEBHMI_NLOHMANN_JSON_SOURCE_DIR="${nlohmann_json_SOURCE_DIR}"
    WEBHMI_EXPECTED_VERSION="${PROJECT_VERSION}"
    WEBHMI_EXPECTED_ARCH="${WEBHMI_EXPECTED_ARCH}"
    WEBHMI_EXPECTED_POINTER_BYTES=${CMAKE_SIZEOF_VOID_P})
# Programs the tests run as a user would (the evaluator, and with the server the daemon and the
# simulator), through the emulator in a cross build, joined with '|' so that it can be one string
# in the source.
string(REPLACE ";" "|" WEBHMI_EMULATOR_JOINED "${CMAKE_CROSSCOMPILING_EMULATOR}")
add_dependencies(webhmi_unit_tests webhmi-rt-eval)
target_compile_definitions(webhmi_unit_tests PRIVATE
    WEBHMI_RT_EVAL_PATH="$<TARGET_FILE:webhmi-rt-eval>"
    WEBHMI_EMULATOR="${WEBHMI_EMULATOR_JOINED}")

# The tests of the server: the API, the library's adapter, the middleware, the daemon. The
# daemon and the simulator are also started as programs, as a user would start them, through
# the emulator in a cross build (joined with '|' so that it can be one string in the source).
if(WEBHMI_BUILD_SERVER)
    target_sources(webhmi_unit_tests PRIVATE
        unit/test_api_commands.cpp
        unit/test_api_contract.cpp
        unit/test_api_end_to_end.cpp
        unit/test_api_routes.cpp
        unit/test_auth_password.cpp
        unit/test_daemon.cpp
        unit/test_daemon_telemetry.cpp
        unit/test_daemon_options.cpp
        unit/test_daemon_process.cpp
        unit/test_httplib_server.cpp
        unit/test_httplib_ws.cpp
        unit/test_http_server_contract.cpp
        capability/test_httplib_websocket.cpp
        unit/test_middleware.cpp
        unit/test_server_bench.cpp
        unit/test_shm_bridge_reader.cpp
        unit/test_static_end_to_end.cpp
        unit/test_ws_contract.cpp)
    target_link_libraries(webhmi_unit_tests PRIVATE webhmi::http_httplib webhmi::api webhmi::daemon
        webhmi_bench_app httplib::httplib)
    target_compile_definitions(webhmi_unit_tests PRIVATE WEBHMI_HTTPLIB_SOURCE_DIR="${httplib_SOURCE_DIR}")
    add_dependencies(webhmi_unit_tests webhmid webhmi-rt-sim webhmi-bench-httplib webhmi-bench-baseline
        webhmi-bench-ws-httplib webhmi-ws-load)
    # What is installed (E9.1, docs/adr/0009): the build tree installed into a staging root, as an
    # image builder does it, and looked at there; the programs run from it, through the emulator in
    # a cross build. A build that links Mongoose is never installed, and says so.
    if(WEBHMI_WITH_MONGOOSE)
        add_test(NAME package_refuses_mongoose
                 COMMAND "${PROJECT_SOURCE_DIR}/scripts/check-package.sh" --refuses-mongoose
                         --build-dir "${PROJECT_BINARY_DIR}")
        set_tests_properties(package_refuses_mongoose PROPERTIES ENVIRONMENT "CMAKE=${CMAKE_COMMAND}")
    elseif(NOT WEBHMI_EXPECTED_ARCH STREQUAL "unknown")
        set(WEBHMI_PACKAGE_TEST_ARCH "${WEBHMI_EXPECTED_ARCH}")
        if(WEBHMI_PACKAGE_TEST_ARCH STREQUAL "arm")
            set(WEBHMI_PACKAGE_TEST_ARCH armv7)
        endif()
        set(WEBHMI_PACKAGE_TEST_ARGS --build-dir "${PROJECT_BINARY_DIR}"
            --arch "${WEBHMI_PACKAGE_TEST_ARCH}" --version "${PROJECT_VERSION}")
        if(CMAKE_CROSSCOMPILING_EMULATOR)
            string(REPLACE ";" " " WEBHMI_PACKAGE_TEST_EMULATOR "${CMAKE_CROSSCOMPILING_EMULATOR}")
            list(APPEND WEBHMI_PACKAGE_TEST_ARGS --emulator "${WEBHMI_PACKAGE_TEST_EMULATOR}")
        endif()
        add_test(NAME package_staging
                 COMMAND "${PROJECT_SOURCE_DIR}/scripts/check-package.sh" ${WEBHMI_PACKAGE_TEST_ARGS})
        set_tests_properties(package_staging PROPERTIES ENVIRONMENT "CMAKE=${CMAKE_COMMAND}")
    endif()
    # The contract every adapter has to meet is run against the Mongoose one too when it is built.
    if(WEBHMI_WITH_MONGOOSE)
        target_sources(webhmi_unit_tests PRIVATE unit/test_mongoose_server.cpp)
        target_link_libraries(webhmi_unit_tests PRIVATE webhmi::http_mongoose)
        target_compile_definitions(webhmi_unit_tests PRIVATE WEBHMI_TEST_MONGOOSE=1)
        add_dependencies(webhmi_unit_tests webhmi-bench-mongoose webhmi-bench-ws-mongoose)
        target_compile_definitions(webhmi_unit_tests PRIVATE
            WEBHMI_BENCH_MONGOOSE_PATH="$<TARGET_FILE:webhmi-bench-mongoose>"
            WEBHMI_BENCH_WS_MONGOOSE_PATH="$<TARGET_FILE:webhmi-bench-ws-mongoose>")
    endif()
    target_compile_definitions(webhmi_unit_tests PRIVATE
        WEBHMI_DAEMON_PATH="$<TARGET_FILE:webhmid>"
        WEBHMI_RT_SIM_PATH="$<TARGET_FILE:webhmi-rt-sim>"
        WEBHMI_BENCH_HTTPLIB_PATH="$<TARGET_FILE:webhmi-bench-httplib>"
        WEBHMI_BENCH_BASELINE_PATH="$<TARGET_FILE:webhmi-bench-baseline>"
        WEBHMI_BENCH_WS_HTTPLIB_PATH="$<TARGET_FILE:webhmi-bench-ws-httplib>"
        WEBHMI_WS_LOAD_PATH="$<TARGET_FILE:webhmi-ws-load>")
endif()
webhmi_configure(webhmi_unit_tests 17)
add_test(NAME webhmi_unit_tests COMMAND webhmi_unit_tests)

# The command line of the simulator, run as the user would run it. The unit
# tests drive the loop in-process; these check that the executable starts, takes
# its options, reports, and refuses what it should. add_test() runs a target
# through CMAKE_CROSSCOMPILING_EMULATOR, so they run under qemu as well.
add_test(NAME rt_sim_cli_runs_and_reports
         COMMAND webhmi-rt-sim --name /webhmi-ctest-cli --duration-ms 200 --period-us 1000)
set_tests_properties(rt_sim_cli_runs_and_reports PROPERTIES
    PASS_REGULAR_EXPRESSION "rt-sim: [0-9]+ cycles at a period of 1000 us.*telemetry push.*status publish")

add_test(NAME rt_sim_cli_help COMMAND webhmi-rt-sim --help)
set_tests_properties(rt_sim_cli_help PROPERTIES PASS_REGULAR_EXPRESSION "usage: webhmi-rt-sim")

add_test(NAME rt_sim_cli_rejects_unknown_options COMMAND webhmi-rt-sim --no-such-option)
set_tests_properties(rt_sim_cli_rejects_unknown_options PROPERTIES
    PASS_REGULAR_EXPRESSION "bad or incomplete option '--no-such-option'")

add_test(NAME rt_sim_cli_rejects_a_bad_number
         COMMAND webhmi-rt-sim --period-us twelve)
set_tests_properties(rt_sim_cli_rejects_a_bad_number PROPERTIES
    PASS_REGULAR_EXPRESSION "bad or incomplete option '--period-us'")

add_test(NAME rt_sim_cli_rejects_a_bad_region_name
         COMMAND webhmi-rt-sim --name no-slash --duration-ms 10)
set_tests_properties(rt_sim_cli_rejects_a_bad_region_name PROPERTIES
    PASS_REGULAR_EXPRESSION "cannot open region 'no-slash': bad region name")

# The command lines of the scripts of the RT validation (tests/rt): they run on a machine that has
# none of the tools they drive.
add_test(NAME rt_scripts_command_lines COMMAND bash "${PROJECT_SOURCE_DIR}/tests/rt/test-scripts.sh")

# The scripts that the release workflow runs (E9.4, docs/adr/0009): the version, the check of a tag, the
# notes with their limits, the checksums and the test of whether CI passed. The workflow cannot be tried
# before a tag, so what it runs is tried here, on trees made for the purpose. Needs jq.
add_test(NAME release_scripts COMMAND bash "${PROJECT_SOURCE_DIR}/tests/release/test-release-scripts.sh")

# scripts/stress.sh, which runs the unit tests as a CI runner does, against a stand-in for them.
add_test(NAME stress_script COMMAND bash "${PROJECT_SOURCE_DIR}/tests/test-stress.sh")

add_test(NAME bench_transport_smoke COMMAND webhmi-bench-transport --ops 3000)
set_tests_properties(bench_transport_smoke PROPERTIES
    PASS_REGULAR_EXPRESSION "shm ring +consumer draining +accepted.*unix socket +consumer stalled +refused")

# The fuzz targets, and the replay of their corpus as a test (docs/adr/0008, section 7).
add_subdirectory(fuzz)
