# SPDX-License-Identifier: Apache-2.0
# Part of webhmi-arm-rt -- embedded web HMI for ARM Linux that coexists with
# real-time workloads.
#
# What `cmake --install` puts where, and the packages CPack makes from it (E9.1, docs/adr/0009,
# section 5). The layout is a distribution's, with the prefix /usr: the systemd units name
# /usr/bin/webhmid and read /etc/webhmi/webhmi.json, and they are checked as files
# (scripts/verify-units.sh, tests/unit/test_deploy_units.cpp), so what is installed is what they
# say.
#
#   <prefix>/bin                 webhmid, webhmi-passwd
#   <prefix>/lib/systemd/system  the three units
#   /etc/webhmi/webhmi.json      the example configuration (absolute: see WEBHMI_SYSCONFDIR)
#   <prefix>/share/webhmi/web    the front end, when -DWEBHMI_WEB_DIST=<dir> is given
#   <prefix>/share/doc/webhmi    documents and licences
#
# For a staging tree, as an image builder does it:
#   DESTDIR=/path/to/rootfs cmake --install build --prefix /usr
# `--prefix` without DESTDIR writes /etc/webhmi/webhmi.json of the machine that runs it.
#
# Not installed: the simulator, the evaluator, the load generator and the benchmarks (tools of the
# validation, run from a checkout), the tests, GoogleTest, and Mongoose, which is never to be
# distributed (D1).

include(GNUInstallDirs)

set(WEBHMI_WEB_DIST "" CACHE PATH
    "The front end to install: the directory that `npm run package` makes (web/dist)")
# Absolute on purpose: the units read /etc/webhmi/webhmi.json whatever the prefix is.
set(WEBHMI_SYSCONFDIR "/etc" CACHE PATH "Where the example configuration is installed (absolute)")
set(WEBHMI_PACKAGE_CONTACT
    "juanlumc1988 <206259738+juanlumc1988@users.noreply.github.com>" CACHE STRING
    "The maintainer field of the .deb")

# What a package of Mongoose-comparison build would have to be: nothing. The install step fails
# rather than make something that cannot be distributed under Apache-2.0.
if(WEBHMI_WITH_MONGOOSE)
    install(CODE "message(FATAL_ERROR \"webhmi: this build links Mongoose (GPL-2.0-only or commercial) \
for the server comparison and is never installed or packaged (docs/adr/0009, section 5)\")")
    return()
endif()

install(TARGETS webhmid webhmi-passwd RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

install(FILES
        "${PROJECT_SOURCE_DIR}/deploy/systemd/webhmid-dedicated.service"
        "${PROJECT_SOURCE_DIR}/deploy/systemd/webhmid-minimal.service"
        "${PROJECT_SOURCE_DIR}/deploy/systemd/webhmid-shared.service"
    DESTINATION lib/systemd/system)

install(FILES "${PROJECT_SOURCE_DIR}/deploy/etc/webhmi.json"
    DESTINATION "${WEBHMI_SYSCONFDIR}/webhmi")

if(WEBHMI_WEB_DIST)
    if(NOT EXISTS "${WEBHMI_WEB_DIST}/index.html")
        message(FATAL_ERROR "webhmi: WEBHMI_WEB_DIST=${WEBHMI_WEB_DIST} has no index.html: it is "
                            "the directory that `npm run package` makes")
    endif()
    install(DIRECTORY "${WEBHMI_WEB_DIST}/" DESTINATION share/webhmi/web)
endif()

set(WEBHMI_DOC_DIR share/doc/webhmi)
install(FILES
        "${PROJECT_SOURCE_DIR}/README.md"
        "${PROJECT_SOURCE_DIR}/CHANGELOG.md"
        "${PROJECT_SOURCE_DIR}/LICENSE"
        "${PROJECT_SOURCE_DIR}/docs/hardware-validation.md"
        "${PROJECT_SOURCE_DIR}/docs/release-limits.md"
    DESTINATION ${WEBHMI_DOC_DIR})
install(FILES "${PROJECT_SOURCE_DIR}/deploy/README.md" DESTINATION ${WEBHMI_DOC_DIR}/deploy)
# The licences of what is in the programs and in the page, and the inventory of the rest (E9.3).
install(DIRECTORY "${PROJECT_SOURCE_DIR}/licenses/" DESTINATION ${WEBHMI_DOC_DIR}/licenses)
install(FILES
        "${PROJECT_SOURCE_DIR}/docs/api/openapi.json"
        "${PROJECT_SOURCE_DIR}/docs/api/telemetry-websocket.json"
        "${PROJECT_SOURCE_DIR}/docs/api/telemetry-websocket.md"
    DESTINATION ${WEBHMI_DOC_DIR}/api)
install(FILES
        "${PROJECT_SOURCE_DIR}/docs/config/README.md"
        "${PROJECT_SOURCE_DIR}/docs/config/webhmi-config.schema.json"
    DESTINATION ${WEBHMI_DOC_DIR}/config)
install(FILES
        "${PROJECT_SOURCE_DIR}/deploy/systemd/examples/cpu-affinity.conf"
        "${PROJECT_SOURCE_DIR}/deploy/systemd/examples/proxy-on-another-host.conf"
    DESTINATION ${WEBHMI_DOC_DIR}/deploy/examples)

# ---- The packages ------------------------------------------------------------

# The architectures the project builds and tests (docs/adr/0006); the spelling of the tarball is
# the roadmap's, the .deb's is Debian's. Any other is not packaged, and says so.
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(WEBHMI_PACKAGE_ARCH aarch64)
    set(WEBHMI_DEB_ARCH     arm64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    set(WEBHMI_PACKAGE_ARCH armv7)
    set(WEBHMI_DEB_ARCH     armhf)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$")
    set(WEBHMI_PACKAGE_ARCH x86_64)
    set(WEBHMI_DEB_ARCH     amd64)
else()
    message(STATUS "webhmi: no package for the processor '${CMAKE_SYSTEM_PROCESSOR}'; "
                   "`cmake --install` still works")
    return()
endif()

set(CPACK_PACKAGE_NAME                "webhmi-arm-rt")
set(CPACK_PACKAGE_VERSION             "${PROJECT_VERSION}")
set(CPACK_PACKAGE_CONTACT             "${WEBHMI_PACKAGE_CONTACT}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY
    "Embedded web HMI for ARM Linux that coexists with real-time workloads")
set(CPACK_PACKAGE_DESCRIPTION
    "The web side of an RT/web pair: a C++ daemon that reads and writes the real-time process\n through shared memory and serves an API, live telemetry and a front end.")
set(CPACK_PACKAGE_HOMEPAGE_URL        "https://github.com/juanlumc1988/webhmi-arm-rt")
set(CPACK_RESOURCE_FILE_LICENSE       "${PROJECT_SOURCE_DIR}/LICENSE")

set(CPACK_GENERATOR "TGZ;DEB")
# Absolute destinations (the /etc of the configuration) are in a package only with this on: with it
# off the .deb has the file and the .tar.gz silently does not.
set(CPACK_SET_DESTDIR                 ON)
set(CPACK_PACKAGING_INSTALL_PREFIX    "/usr")
# A root file system to extract with `tar -C /`, not a directory with a name.
set(CPACK_INCLUDE_TOPLEVEL_DIRECTORY  OFF)
set(CPACK_STRIP_FILES                 ON)

set(CPACK_PACKAGE_FILE_NAME   "webhmi-arm-rt-${PROJECT_VERSION}-${WEBHMI_PACKAGE_ARCH}")
set(CPACK_DEBIAN_FILE_NAME    "webhmi-arm-rt_${PROJECT_VERSION}_${WEBHMI_DEB_ARCH}.deb")

# With CPACK_SET_DESTDIR on, a package is made for CMAKE_INSTALL_PREFIX, and the units name /usr/bin:
# a build that was configured for another prefix makes a package whose units start nothing. CPack runs
# this script on the files it is about to pack, and stops if the daemon is not where the units say.
file(WRITE "${CMAKE_BINARY_DIR}/packaging/check-prefix.cmake" [=[
if(NOT EXISTS "${CPACK_TEMPORARY_DIRECTORY}/usr/bin/webhmid")
    message(FATAL_ERROR "webhmi: the package has no usr/bin/webhmid: configure with "
                        "-DCMAKE_INSTALL_PREFIX=/usr to make packages (scripts/package.sh does)")
endif()
]=])
set(CPACK_PRE_BUILD_SCRIPTS "${CMAKE_BINARY_DIR}/packaging/check-prefix.cmake")

set(CPACK_DEBIAN_PACKAGE_ARCHITECTURE "${WEBHMI_DEB_ARCH}")
set(CPACK_DEBIAN_PACKAGE_SECTION      "web")
set(CPACK_DEBIAN_PACKAGE_PRIORITY     "optional")
# At least what the binaries ask of the C library and of libstdc++ (the highest GLIBC_ and
# GLIBCXX_ symbol version they use, for the toolchain of the CI, GCC 13 on glibc 2.39).
# scripts/check-package.sh holds these to the binaries of every package that is made, so a newer
# toolchain that needs more fails there and not on a board.
set(CPACK_DEBIAN_PACKAGE_DEPENDS      "libc6 (>= 2.38), libstdc++6 (>= 13.1), libgcc-s1")
# The configuration is the administrator's once it is installed: dpkg asks before replacing it.
file(WRITE "${CMAKE_BINARY_DIR}/packaging/conffiles" "/etc/webhmi/webhmi.json\n")
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA "${CMAKE_BINARY_DIR}/packaging/conffiles")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)

include(CPack)
