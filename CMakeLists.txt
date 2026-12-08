# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.

cmake_minimum_required(VERSION 3.20)
project(webhmi-arm-rt VERSION 1.0.0 LANGUAGES CXX)

option(WEBHMI_BUILD_TESTS  "Build the unit tests" ON)
option(WEBHMI_BUILD_SERVER "Build the HTTP server and the daemon" ON)
option(WEBHMI_WERROR      "Treat warnings as errors" OFF)
# The libFuzzer programs of tests/fuzz (docs/adr/0008, section 7). Clang only, and meant to be
# configured with -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined,fuzzer-no-link" so that what they
# call is instrumented too. The replay of the corpus is an ordinary test and needs none of this.
option(WEBHMI_FUZZ        "Build the libFuzzer targets (Clang)" OFF)
# The Mongoose adapter of the server spike (E5.3, docs/adr/0005). Off by default and never part of
# the product's build: Mongoose is GPL-2.0-only or commercial, which is not compatible with
# distributing this project's binaries under Apache-2.0 (D1). Fetched at configure time, pinned by
# tag and commit, never vendored.
option(WEBHMI_WITH_MONGOOSE "Build the Mongoose adapter, to compare it (GPLv2 or commercial)" OFF)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# A single-config generator with no build type would build with no
# optimisation and no debug info at all, which is never what anyone wants.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Build type" FORCE)
endif()

# Warnings apply to our own targets only. Third-party code is added with its
# include directories marked SYSTEM, and gets none of these flags.
set(WEBHMI_WARNINGS -Wall -Wextra -Wpedantic -Wshadow -Wconversion)
if(WEBHMI_WERROR)
    list(APPEND WEBHMI_WARNINGS -Werror)
endif()

# webhmi_configure(<target> <cxx-standard>)
#
# The standard is a per-target decision (docs/adr/0001): the application is
# C++17, while the RT-facing bridge headers will be C++11 so that they build
# with the oldest toolchain a BSP may ship.
function(webhmi_configure target std)
    set_target_properties(${target} PROPERTIES
        CXX_STANDARD          ${std}
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS        OFF)
    target_compile_options(${target} PRIVATE ${WEBHMI_WARNINGS})
endfunction()

# Static only: the target is an embedded device, and a shared library would
# add a loader dependency and an ABI surface nobody asked for.
add_library(webhmi_core STATIC src/core/version.cpp src/net/address.cpp)
add_library(webhmi::core ALIAS webhmi_core)
target_include_directories(webhmi_core PUBLIC include)
target_compile_definitions(webhmi_core PRIVATE WEBHMI_VERSION_STRING="${PROJECT_VERSION}")
webhmi_configure(webhmi_core 17)

find_package(Threads REQUIRED)

include(WebhmiDependencies)

# The RT<->web bridge is shared with the real-time side, so it is C++11
# (docs/adr/0001) and does not depend on webhmi_core.
add_library(webhmi_bridge STATIC
    src/bridge/contract.cpp
    src/bridge/cxx11_check.cpp
    src/bridge/shm_region.cpp
    src/bridge/command_channel.cpp)
add_library(webhmi::bridge ALIAS webhmi_bridge)
target_include_directories(webhmi_bridge PUBLIC include)
webhmi_configure(webhmi_bridge 11)
# shm_open lives in librt before glibc 2.34 and in libc after; the library is
# still present as a stub on newer systems, so linking it when found is safe.
find_library(WEBHMI_RT_LIBRARY rt)
if(WEBHMI_RT_LIBRARY)
    target_link_libraries(webhmi_bridge PUBLIC ${WEBHMI_RT_LIBRARY})
endif()

# What the login needs (docs/adr/0008): SHA-256, HMAC, PBKDF2, random bytes and the text
# encodings of a token and a hash. In the tree, so that no TLS library comes in for it; nothing here
# uses the HTTP library or the bridge.
add_library(webhmi_security STATIC
    src/security/sha256.cpp
    src/security/random.cpp
    src/security/password.cpp
    src/security/credentials.cpp
    src/security/session.cpp
    src/security/login.cpp)
add_library(webhmi::security ALIAS webhmi_security)
target_include_directories(webhmi_security PUBLIC include)
target_link_libraries(webhmi_security PUBLIC Threads::Threads)
webhmi_configure(webhmi_security 17)

# The application's HTTP vocabulary, router and server interface. No HTTP
# library in here: adapters for those are separate targets.
add_library(webhmi_http STATIC
    src/http/types.cpp
    src/http/router.cpp
    src/http/fake_server.cpp
    src/http/static_site.cpp
    src/http/static_loader.cpp
    src/http/middleware.cpp
    src/http/auth.cpp
    src/http/auth_password.cpp
    src/http/cookie.cpp
    src/http/limits.cpp
    src/http/guard.cpp
    src/http/security_headers.cpp
    src/http/forwarded.cpp
    src/http/audit.cpp
    src/http/ws_support.cpp)
add_library(webhmi::http ALIAS webhmi_http)
target_include_directories(webhmi_http PUBLIC include)
target_link_libraries(webhmi_http PUBLIC webhmi::security webhmi::core)
webhmi_configure(webhmi_http 17)

# The record of who asked what (E6.4, docs/adr/0008): a queue that never makes a request wait, a
# thread that writes it, and a file that rotates. It is an IAuditSink of the HTTP layer.
add_library(webhmi_audit STATIC src/audit/audit_log.cpp)
add_library(webhmi::audit ALIAS webhmi_audit)
target_include_directories(webhmi_audit PUBLIC include)
target_link_libraries(webhmi_audit PUBLIC webhmi::http Threads::Threads)
webhmi_configure(webhmi_audit 17)

# The telemetry of the web side (E4, docs/adr/0007): the pump that takes the RT side's events off the
# ring and the messages the clients get. It sees the bridge reader as an interface and the
# WebSocket layer as a sink, so nothing of the HTTP library is in it and it is built whatever
# WEBHMI_BUILD_SERVER says.
add_library(webhmi_telemetry STATIC
    src/telemetry/frame.cpp
    src/telemetry/hub.cpp
    src/telemetry/protocol.cpp
    src/telemetry/pump.cpp)
add_library(webhmi::telemetry ALIAS webhmi_telemetry)
target_include_directories(webhmi_telemetry PUBLIC include)
target_link_libraries(webhmi_telemetry
    PUBLIC  webhmi::bridge webhmi::http Threads::Threads
    PRIVATE nlohmann_json::nlohmann_json)
webhmi_configure(webhmi_telemetry 17)

# The configuration and the resource profiles: a pure library, nothing in it opens
# a file or touches the process. JSON is included only from its sources.
add_library(webhmi_config STATIC
    src/config/config.cpp
    src/config/profiles.cpp
    src/config/strict_json.cpp)
add_library(webhmi::config ALIAS webhmi_config)
target_include_directories(webhmi_config PUBLIC include)
target_link_libraries(webhmi_config PRIVATE webhmi::bridge webhmi::core nlohmann_json::nlohmann_json)
webhmi_configure(webhmi_config 17)

# What the web side asks of the operating system for itself (CPUs, scheduling, niceness,
# limits), behind an interface with a fake, and applying a configuration's settings.
add_library(webhmi_platform STATIC
    src/platform/linux_os_resources.cpp
    src/platform/apply_resources.cpp)
add_library(webhmi::platform ALIAS webhmi_platform)
target_include_directories(webhmi_platform PUBLIC include)
target_link_libraries(webhmi_platform PUBLIC webhmi::config)
webhmi_configure(webhmi_platform 17)

# The RT-process stand-in: a library, so that tests can drive its loop, and a
# command that wraps it.
add_library(webhmi_rt_sim STATIC tools/rt_sim/rt_sim.cpp)
add_library(webhmi::rt_sim ALIAS webhmi_rt_sim)
target_include_directories(webhmi_rt_sim PUBLIC tools)
target_link_libraries(webhmi_rt_sim PUBLIC webhmi::bridge)
webhmi_configure(webhmi_rt_sim 17)

add_executable(webhmi-rt-sim tools/rt_sim/main.cpp)
target_link_libraries(webhmi-rt-sim PRIVATE webhmi::rt_sim)
webhmi_configure(webhmi-rt-sim 17)

# The evaluator of the RT validation (E7.1): reads cyclictest's JSON and decides whether the deadline
# was kept with the web side up. A library, so that it is tested, and the command the scripts of
# tests/rt call.
add_library(webhmi_rt_eval STATIC tools/rt_eval/rt_eval.cpp)
add_library(webhmi::rt_eval ALIAS webhmi_rt_eval)
target_include_directories(webhmi_rt_eval PUBLIC tools)
target_link_libraries(webhmi_rt_eval PRIVATE nlohmann_json::nlohmann_json)
webhmi_configure(webhmi_rt_eval 17)

add_executable(webhmi-rt-eval tools/rt_eval/main.cpp)
target_link_libraries(webhmi-rt-eval PRIVATE webhmi::rt_eval)
webhmi_configure(webhmi-rt-eval 17)

# The tool that makes a user's line for the credentials file (docs/adr/0008). A library, so
# that it is tested, and the command the operator runs.
add_library(webhmi_passwd STATIC tools/passwd/passwd.cpp)
add_library(webhmi::passwd ALIAS webhmi_passwd)
target_include_directories(webhmi_passwd PUBLIC tools)
target_link_libraries(webhmi_passwd PUBLIC webhmi::security)
webhmi_configure(webhmi_passwd 17)

add_executable(webhmi-passwd tools/passwd/main.cpp)
target_link_libraries(webhmi-passwd PRIVATE webhmi::passwd)
webhmi_configure(webhmi-passwd 17)

# What the two transports considered for the RT<->web link cost the RT side
# (docs/adr/0002). A tool, run by hand; the tests only smoke-test it.
add_executable(webhmi-bench-transport tools/bench_transport/bench_transport.cpp)
target_include_directories(webhmi-bench-transport PRIVATE tools)
target_link_libraries(webhmi-bench-transport PRIVATE webhmi::bridge Threads::Threads)
webhmi_configure(webhmi-bench-transport 17)

if(WEBHMI_BUILD_SERVER)
    # The API: the endpoints and the reader of the bridge behind them. JSON is
    # included only from the sources, not from the public headers.
    add_library(webhmi_api STATIC
        src/api/auth_routes.cpp
        src/api/command_routes.cpp
        src/api/routes.cpp
        src/api/shm_bridge_reader.cpp)
    add_library(webhmi::api ALIAS webhmi_api)
    target_link_libraries(webhmi_api
        PUBLIC  webhmi::http webhmi::bridge webhmi::audit
        PRIVATE webhmi::core nlohmann_json::nlohmann_json)
    webhmi_configure(webhmi_api 17)

    # The adapter for cpp-httplib. The library is only included from this
    # target's one source file, so the rest of the project never compiles it.
    add_library(webhmi_http_httplib STATIC src/http/httplib/httplib_server.cpp)
    add_library(webhmi::http_httplib ALIAS webhmi_http_httplib)
    target_link_libraries(webhmi_http_httplib PUBLIC webhmi::http PRIVATE httplib::httplib)
    webhmi_configure(webhmi_http_httplib 17)

    # The daemon: everything webhmid does, as a library so that it can be tested
    # in-process, and the executable that adds the command line and the signals.
    add_library(webhmi_daemon STATIC
        src/daemon/options.cpp
        src/daemon/daemon.cpp)
    add_library(webhmi::daemon ALIAS webhmi_daemon)
    target_link_libraries(webhmi_daemon
        PUBLIC  webhmi::api webhmi::audit webhmi::http webhmi::http_httplib webhmi::bridge webhmi::config
                webhmi::platform webhmi::telemetry)
    webhmi_configure(webhmi_daemon 17)

    add_executable(webhmid src/daemon/main.cpp)
    target_link_libraries(webhmid PRIVATE webhmi::daemon webhmi::core Threads::Threads)
    webhmi_configure(webhmid 17)

    # The server spike (E5, docs/adr/0005): the same minimal application behind each adapter,
    # one executable per adapter made from one source, and one with no adapter as the baseline
    # to subtract. Run by hand through scripts/bench-server.sh; the tests only smoke-test it.
    add_library(webhmi_bench_app STATIC tools/server_bench/bench_app.cpp)
    target_include_directories(webhmi_bench_app PUBLIC tools/server_bench)
    target_link_libraries(webhmi_bench_app PUBLIC webhmi::http)
    webhmi_configure(webhmi_bench_app 17)

    add_executable(webhmi-bench-baseline tools/server_bench/main.cpp)
    target_link_libraries(webhmi-bench-baseline PRIVATE webhmi_bench_app Threads::Threads)
    webhmi_configure(webhmi-bench-baseline 17)

    # The WebSocket load generator of the RT validation (E7.2): clients that open a URL and read.
    add_executable(webhmi-ws-load tools/ws_load/main.cpp)
    target_link_libraries(webhmi-ws-load PRIVATE httplib::httplib Threads::Threads)
    webhmi_configure(webhmi-ws-load 17)

    # What a WebSocket connection costs, on the library's own API (the interface has none until E4).
    add_executable(webhmi-bench-ws-httplib tools/server_bench/probes/ws_httplib.cpp)
    target_link_libraries(webhmi-bench-ws-httplib PRIVATE httplib::httplib Threads::Threads)
    webhmi_configure(webhmi-bench-ws-httplib 17)

    add_executable(webhmi-bench-httplib tools/server_bench/main.cpp)
    target_compile_definitions(webhmi-bench-httplib PRIVATE WEBHMI_BENCH_HTTPLIB)
    target_link_libraries(webhmi-bench-httplib
        PRIVATE webhmi_bench_app webhmi::http_httplib Threads::Threads)
    webhmi_configure(webhmi-bench-httplib 17)

    if(WEBHMI_WITH_MONGOOSE)
        # Mongoose is one C file. It is built as the project's own targets are not: without our
        # warnings (they are not ours to fix), and with the definitions its structures depend on
        # shared with whoever includes the header, so that both sides see the same layout.
        enable_language(C)
        add_library(webhmi_mongoose STATIC "${mongoose_SOURCE_DIR}/mongoose.c")
        target_include_directories(webhmi_mongoose SYSTEM PUBLIC "${mongoose_SOURCE_DIR}")
        target_compile_definitions(webhmi_mongoose PUBLIC MG_ENABLE_LOG=0)
        target_link_libraries(webhmi_mongoose PUBLIC Threads::Threads)

        add_library(webhmi_http_mongoose STATIC src/http/mongoose_server.cpp)
        add_library(webhmi::http_mongoose ALIAS webhmi_http_mongoose)
        target_link_libraries(webhmi_http_mongoose PUBLIC webhmi::http PRIVATE webhmi_mongoose)
        webhmi_configure(webhmi_http_mongoose 17)

        add_executable(webhmi-bench-ws-mongoose tools/server_bench/probes/ws_mongoose.cpp)
        target_link_libraries(webhmi-bench-ws-mongoose PRIVATE webhmi_mongoose Threads::Threads)
        webhmi_configure(webhmi-bench-ws-mongoose 17)

        add_executable(webhmi-bench-mongoose tools/server_bench/main.cpp)
        target_compile_definitions(webhmi-bench-mongoose PRIVATE WEBHMI_BENCH_MONGOOSE)
        target_link_libraries(webhmi-bench-mongoose
            PRIVATE webhmi_bench_app webhmi::http_mongoose Threads::Threads)
        webhmi_configure(webhmi-bench-mongoose 17)
    endif()
endif()

# What is installed and packaged (E9.1, docs/adr/0009): the daemon, its tools, the units, the
# example configuration and the documents. Only with the server: there is no daemon without it.
if(WEBHMI_BUILD_SERVER)
    include(WebhmiPackaging)
endif()

if(WEBHMI_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
