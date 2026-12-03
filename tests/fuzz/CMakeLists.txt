# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.

# Fuzz targets (docs/adr/0008, section 7). Each source in targets/ defines the libFuzzer entry
# point LLVMFuzzerTestOneInput and nothing else, so that it is built twice:
#
#   * into webhmi-fuzz-replay, which runs every target over its corpus (corpus/<target>/) as an
#     ordinary test in every configuration, GCC, armv7 and aarch64 under qemu-user and the
#     sanitizers included: what the fuzzing found stays found. The entry points are renamed
#     (webhmi_fuzz_<target>) so that they can live in one program.
#   * with WEBHMI_FUZZ=ON (Clang), into webhmi-fuzz-<target>, which is libFuzzer's own program.
#
# The routes and the chain need the API, which is part of the server.

set(WEBHMI_FUZZ_TARGETS decode router config ws_message headers credentials)
set(WEBHMI_FUZZ_COMMON_LIBS webhmi::core webhmi::http webhmi::security webhmi::config
    webhmi::telemetry nlohmann_json::nlohmann_json)
if(WEBHMI_BUILD_SERVER)
    list(APPEND WEBHMI_FUZZ_TARGETS login chain command)
    list(APPEND WEBHMI_FUZZ_COMMON_LIBS webhmi::api)
endif()

add_executable(webhmi-fuzz-replay replay_main.cpp fuzz_targets.cpp)
target_include_directories(webhmi-fuzz-replay PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(webhmi-fuzz-replay PRIVATE ${WEBHMI_FUZZ_COMMON_LIBS})
webhmi_configure(webhmi-fuzz-replay 17)
if(WEBHMI_BUILD_SERVER)
    target_compile_definitions(webhmi-fuzz-replay PRIVATE WEBHMI_FUZZ_WITH_API=1)
endif()

foreach(name IN LISTS WEBHMI_FUZZ_TARGETS)
    set(object webhmi_fuzz_object_${name})
    add_library(${object} OBJECT targets/${name}.cpp)
    target_include_directories(${object} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(${object} PRIVATE ${WEBHMI_FUZZ_COMMON_LIBS})
    target_compile_definitions(${object} PRIVATE LLVMFuzzerTestOneInput=webhmi_fuzz_${name})
    webhmi_configure(${object} 17)
    target_sources(webhmi-fuzz-replay PRIVATE $<TARGET_OBJECTS:${object}>)

    if(WEBHMI_FUZZ)
        if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            message(FATAL_ERROR "WEBHMI_FUZZ needs Clang (libFuzzer); this is ${CMAKE_CXX_COMPILER_ID}")
        endif()
        add_executable(webhmi-fuzz-${name} targets/${name}.cpp)
        target_include_directories(webhmi-fuzz-${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
        target_link_libraries(webhmi-fuzz-${name} PRIVATE ${WEBHMI_FUZZ_COMMON_LIBS})
        target_compile_options(webhmi-fuzz-${name} PRIVATE -fsanitize=fuzzer-no-link)
        target_link_options(webhmi-fuzz-${name} PRIVATE -fsanitize=fuzzer)
        webhmi_configure(webhmi-fuzz-${name} 17)
    endif()
endforeach()

add_test(NAME fuzz_corpus_replay
         COMMAND webhmi-fuzz-replay ${CMAKE_CURRENT_SOURCE_DIR}/corpus)
