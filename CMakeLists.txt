cmake_minimum_required(VERSION 3.25)
# Presets format 6 and the dependency discovery options require CMake 3.25.

# Keep the private download credential out of compiler probes and build children.
# This is a normal, non-cache variable, consumed only by the SDK downloader.
set(_SUNSHINE_RTX_VIDEO_SDK_TOKEN "$ENV{RTX_VIDEO_SDK_TOKEN}")
if (_SUNSHINE_RTX_VIDEO_SDK_TOKEN STREQUAL "")
    set(_SUNSHINE_RTX_VIDEO_SDK_TOKEN "$ENV{DRIVER_DOWNLOAD_TOKEN}")
endif ()
unset(ENV{RTX_VIDEO_SDK_TOKEN})
unset(ENV{DRIVER_DOWNLOAD_TOKEN})

project(Sunshine VERSION 0.0.0
        DESCRIPTION "Self-hosted game stream host for Moonlight"
        HOMEPAGE_URL "https://alkaidlab.com/sunshine")

# This repository ships a Windows-only product. The Linux and macOS build paths
# inherited from upstream are not maintained here, and reaching them only yields
# unrelated errors deep inside the packaging and dependency rules (see #1659).
# Fail fast, and say where the platform build still lives.
if(NOT WIN32)
    message(FATAL_ERROR
            "Foundation Sunshine builds on Windows only. "
            "The Linux/macOS build paths inherited from upstream are unmaintained; "
            "use LizardByte/Sunshine for those platforms.")
endif()

set(PROJECT_LICENSE "GPL-3.0-only")

set(PROJECT_FQDN "sunshine.alkaidlab.com")

set(PROJECT_BRIEF_DESCRIPTION "GameStream host for Moonlight")  # must be <= 35 characters

set(PROJECT_LONG_DESCRIPTION "Offering low latency, cloud gaming server capabilities with support for AMD, Intel, \
and Nvidia GPUs for hardware encoding. Software encoding is also available. You can connect to Sunshine from any \
Moonlight client on a variety of devices. A web UI is provided to allow configuration, and client pairing, from \
your favorite web browser. Pair from the local server or any mobile device.")

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    message(STATUS "Setting build type to 'Release' as none was specified.")
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the type of build." FORCE)
endif()

# set the module path, used for includes
set(CMAKE_MODULE_PATH "${CMAKE_SOURCE_DIR}/cmake")

# export compile_commands.json
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# set version info for this build
include(${CMAKE_MODULE_PATH}/prep/build_version.cmake)
# build identity: full commit, channel, UTC build time, variant, package
include(${CMAKE_MODULE_PATH}/prep/build_info.cmake)

# cmake build flags
include(${CMAKE_MODULE_PATH}/prep/options.cmake)
include(${CMAKE_MODULE_PATH}/targets/project_options.cmake)

# initial prep
include(${CMAKE_MODULE_PATH}/prep/init.cmake)

# configure special package files, such as sunshine.desktop, Flatpak manifest, Portfile , etc.
include(${CMAKE_MODULE_PATH}/prep/special_package_configuration.cmake)

# Exit early if END_BUILD is ON, i.e. when only generating package manifests
if(${END_BUILD})
    return()
endif()

# project constants
include(${CMAKE_MODULE_PATH}/prep/constants.cmake)

# load macros
include(${CMAKE_MODULE_PATH}/macros/common.cmake)

# load dependencies
include(${CMAKE_MODULE_PATH}/dependencies/common.cmake)
include(${CMAKE_MODULE_PATH}/dependencies/boost_separate.cmake)

# Standalone DS5 and USB/IP semantic cores. These plain-C libraries have no
# dependency on the Platform Runtime or Module SDK.
add_subdirectory("${CMAKE_SOURCE_DIR}/third-party/alkaidlab-ds5-core")
# STUN wire codec of the Platform (core/network/stun), used by the network overview.
add_subdirectory("${CMAKE_SOURCE_DIR}/third-party/alkaidlab-stun-codec")
# Brotli decoder for the single-copy precompressed Web UI assets.
add_subdirectory("${CMAKE_SOURCE_DIR}/third-party/brotli")

# Explicit inventories are shared by the host and its test variant.
include(${CMAKE_MODULE_PATH}/sources/host.cmake)

# setup compile definitions
include(${CMAKE_MODULE_PATH}/compile_definitions/common.cmake)

# target definitions
include(${CMAKE_MODULE_PATH}/targets/beast_http.cmake)
include(${CMAKE_MODULE_PATH}/targets/core.cmake)
include(${CMAKE_MODULE_PATH}/targets/common.cmake)
include(${CMAKE_MODULE_PATH}/targets/precompiled_headers.cmake)

# packaging
include(${CMAKE_MODULE_PATH}/packaging/common.cmake)
