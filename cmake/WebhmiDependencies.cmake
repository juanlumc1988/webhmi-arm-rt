# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# Third-party dependencies, fetched at configure time and pinned twice: by tag
# (so the clone can be shallow and fast) and by commit (so a tag that moved
# upstream fails the configure instead of silently changing the build).
#
# Why git and not release tarballs: GitHub's /archive/ tarballs are not
# byte-stable across their history and are blocked outright by some egress
# proxies, while a shallow git clone of a tag works anywhere git does.
#
# Offline or air-gapped builds: point FetchContent at a local copy, e.g.
#   -DFETCHCONTENT_SOURCE_DIR_GOOGLETEST=/mirror/googletest
# A git checkout given that way is still verified against the pinned commit;
# a plain directory is used as-is and the configure log says so.
# -DWEBHMI_SKIP_DEPENDENCY_VERIFY=ON disables the check entirely -- for trying
# a newer version on purpose, never for a release build.
#
# Which ones are fetched depends on what is being built: GoogleTest only with the
# tests, the HTTP library only with the server (WEBHMI_BUILD_SERVER).
#
# Licences, all compatible with Apache-2.0:
#   GoogleTest      BSD-3-Clause
#   cpp-httplib     MIT
#   nlohmann/json   MIT
#   Mongoose        GPL-2.0-only or commercial: NOT compatible. Only with WEBHMI_WITH_MONGOOSE=ON,
#                   for the comparison of the server spike, never in a build that is distributed.

include(FetchContent)

option(WEBHMI_SKIP_DEPENDENCY_VERIFY
       "Do not check fetched dependencies against their pinned commits" OFF)

find_package(Git REQUIRED)

# webhmi_declare(<name> <repository> <tag> <commit> [extra FetchContent args...])
function(webhmi_declare name repository tag commit)
    FetchContent_Declare(${name}
        GIT_REPOSITORY ${repository}
        GIT_TAG        ${tag}
        GIT_SHALLOW    TRUE
        GIT_PROGRESS   FALSE
        ${ARGN})
    set_property(GLOBAL PROPERTY WEBHMI_PINNED_COMMIT_${name} ${commit})
    set_property(GLOBAL PROPERTY WEBHMI_PINNED_TAG_${name} ${tag})
endfunction()

# Must run after FetchContent_MakeAvailable(<name>).
function(webhmi_verify name)
    if(WEBHMI_SKIP_DEPENDENCY_VERIFY)
        return()
    endif()
    get_property(expected GLOBAL PROPERTY WEBHMI_PINNED_COMMIT_${name})
    get_property(tag GLOBAL PROPERTY WEBHMI_PINNED_TAG_${name})
    string(TOLOWER ${name} lname)
    set(dir "${${lname}_SOURCE_DIR}")
    if(NOT EXISTS "${dir}/.git")
        message(STATUS "webhmi: ${name} taken from ${dir} as-is (not a git checkout, commit not verified)")
        return()
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" rev-parse HEAD
        WORKING_DIRECTORY "${dir}"
        OUTPUT_VARIABLE actual
        OUTPUT_STRIP_TRAILING_WHITESPACE
        RESULT_VARIABLE rc)
    if(NOT rc EQUAL 0 OR NOT actual STREQUAL expected)
        message(FATAL_ERROR
            "webhmi: ${name} at ${dir} is commit '${actual}', but ${tag} is pinned to ${expected}.\n"
            "Either the upstream tag moved or a different checkout was supplied. "
            "Re-pin deliberately in cmake/WebhmiDependencies.cmake, or pass "
            "-DWEBHMI_SKIP_DEPENDENCY_VERIFY=ON to accept it for this build tree.")
    endif()
endfunction()

# Re-export a target's include directories as system ones, so -Werror on our
# code never trips over a warning in somebody else's header. (FetchContent has
# a SYSTEM keyword only from CMake 3.25.)
function(webhmi_as_system target)
    get_target_property(aliased ${target} ALIASED_TARGET)
    if(aliased)
        set(target ${aliased})
    endif()
    get_target_property(dirs ${target} INTERFACE_INCLUDE_DIRECTORIES)
    if(dirs)
        set_target_properties(${target} PROPERTIES INTERFACE_SYSTEM_INCLUDE_DIRECTORIES "${dirs}")
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Pins. Changing one is a reviewed change: bump tag and commit together.
# ---------------------------------------------------------------------------

# 1.17 is the first line that requires C++17, which is what the application and
# its tests are built with (docs/adr/0001).
webhmi_declare(googletest
    https://github.com/google/googletest.git
    v1.17.0 52eb8108c5bdec04579160ae17225d66034bd723)

# The server library of the first adapter (E2.2). Header-only; it speaks plain
# HTTP and answers on the thread pool this project hands it. Whether a different
# server replaces it is the question of the spike in E5.
webhmi_declare(httplib
    https://github.com/yhirose/cpp-httplib.git
    v0.69.0 22a57ffeba9f319d529ae8a1380773eaee591678)

# The server library of the comparison of E5.3, fetched only with -DWEBHMI_WITH_MONGOOSE=ON.
# GPL-2.0-only or commercial (see mongoose.h): incompatible with Apache-2.0 in one binary, so it is
# opt-in, fetched here and never vendored. A tag that is annotated: the commit is the one it points to.
webhmi_declare(mongoose
    https://github.com/cesanta/mongoose.git
    7.24 91b87a6bd8568f101680d4fc0db3d8773f74eb6c)

# JSON for the API and, later, the configuration files (D4: JSON, one format).
# A tag that is annotated: the commit below is the one it points to (`git
# ls-remote` lists it on the `^{}` line, not on the tag's own line).
webhmi_declare(nlohmann_json
    https://github.com/nlohmann/json.git
    v3.12.0 55f93686c01528224f448c19128836e7df245f72)

# ---- GoogleTest + GoogleMock ------------------------------------------------

if(WEBHMI_BUILD_TESTS)
    set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
    set(BUILD_GMOCK   ON  CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)
    webhmi_verify(googletest)
    foreach(t gtest gtest_main gmock gmock_main)
        webhmi_as_system(${t})
    endforeach()
endif()

# ---- cpp-httplib ------------------------------------------------------------

if(WEBHMI_BUILD_SERVER)
    # By default the library links OpenSSL, zlib, Brotli and zstd if it finds them
    # on the machine, so the same source would build into different binaries on
    # different hosts. Nothing is used implicitly: TLS and compression are
    # decisions of their own (E6), not what happens to be installed.
    foreach(feature OPENSSL WOLFSSL MBEDTLS ZLIB BROTLI ZSTD)
        set(HTTPLIB_USE_${feature}_IF_AVAILABLE OFF CACHE BOOL "" FORCE)
    endforeach()
    set(HTTPLIB_USE_NON_BLOCKING_GETADDRINFO OFF CACHE BOOL "" FORCE)  # nothing here resolves names
    set(HTTPLIB_COMPILE OFF CACHE BOOL "" FORCE)                       # header-only, no Python step
    set(HTTPLIB_INSTALL OFF CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(httplib)
    webhmi_verify(httplib)
    webhmi_as_system(httplib)
endif()

# ---- Mongoose (opt-in) ------------------------------------------------------

if(WEBHMI_BUILD_SERVER AND WEBHMI_WITH_MONGOOSE)
    message(WARNING "webhmi: WEBHMI_WITH_MONGOOSE is on. Mongoose is GPL-2.0-only or commercial: "
                    "a binary that links it cannot be distributed under Apache-2.0. This build is "
                    "for measuring, not for shipping.")
    # The repository has no CMakeLists.txt: this only fetches it, the target is made in the
    # project's own CMakeLists.txt.
    FetchContent_MakeAvailable(mongoose)
    webhmi_verify(mongoose)
endif()

# ---- nlohmann/json ----------------------------------------------------------

# The configuration reads JSON whether or not the server is built, so this is not
# inside the server's block.
set(JSON_BuildTests OFF CACHE BOOL "" FORCE)
set(JSON_Install    OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(nlohmann_json)
webhmi_verify(nlohmann_json)
webhmi_as_system(nlohmann_json)
