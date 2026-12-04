# linux specific compile definitions

add_compile_definitions(SUNSHINE_PLATFORM="linux")

# AppImage
if(${SUNSHINE_BUILD_APPIMAGE})
    # use relative assets path for AppImage
    string(REPLACE "${CMAKE_INSTALL_PREFIX}" ".${CMAKE_INSTALL_PREFIX}" SUNSHINE_ASSETS_DIR_DEF ${SUNSHINE_ASSETS_DIR})
endif()

# cuda
set(CUDA_FOUND OFF)
if(${SUNSHINE_ENABLE_CUDA})
    include(CheckLanguage)
    check_language(CUDA)

    if(CMAKE_CUDA_COMPILER)
        set(CUDA_FOUND ON)
        enable_language(CUDA)

        message(STATUS "CUDA Compiler Version: ${CMAKE_CUDA_COMPILER_VERSION}")

        # An explicit -DCMAKE_CUDA_ARCHITECTURES wins: building the whole
        # compatibility ladder below costs minutes per CUDA object, and a modern
        # toolkit dropped most of it anyway (CUDA 13 removed everything below
        # Turing, and passing a dropped architecture aborts nvcc with
        # "Unsupported gpu architecture"). Otherwise fall back to the ladder.
        if(CMAKE_CUDA_ARCHITECTURES)
            message(STATUS "CUDA Architectures (from the cache): ${CMAKE_CUDA_ARCHITECTURES}")
        else()
        set(CMAKE_CUDA_ARCHITECTURES "")

        # https://tech.amikelive.com/node-930/cuda-compatibility-of-nvidia-display-gpu-drivers/
        if(CMAKE_CUDA_COMPILER_VERSION VERSION_LESS 6.5)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 10)
        elseif(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 6.5)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 50 52)
        endif()

        if(CMAKE_CUDA_COMPILER_VERSION VERSION_LESS 7.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 11)
        elseif(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER 7.6)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 60 61 62)
        endif()

        # https://docs.nvidia.com/cuda/archive/9.2/cuda-compiler-driver-nvcc/index.html
        if(CMAKE_CUDA_COMPILER_VERSION VERSION_LESS 9.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 20)
        elseif(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 9.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 70)
        endif()

        # https://docs.nvidia.com/cuda/archive/10.0/cuda-compiler-driver-nvcc/index.html
        if(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 10.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 72 75)
        endif()

        # https://docs.nvidia.com/cuda/archive/11.0/cuda-compiler-driver-nvcc/index.html
        if(CMAKE_CUDA_COMPILER_VERSION VERSION_LESS 11.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 30)
        elseif(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 11.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 80)
        endif()

        # https://docs.nvidia.com/cuda/archive/11.8.0/cuda-compiler-driver-nvcc/index.html
        if(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 11.8)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 86 87 89 90)
        endif()

        if(CMAKE_CUDA_COMPILER_VERSION VERSION_LESS 12.0)
            list(APPEND CMAKE_CUDA_ARCHITECTURES 35)
        endif()

        # Architectures the toolkit itself no longer accepts would make every
        # CUDA object fail to compile, so drop them after building the ladder.
        if(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 13.0)
            list(REMOVE_ITEM CMAKE_CUDA_ARCHITECTURES 10 11 20 30 35 37 50 52 60 61 62 70 72)
        elseif(CMAKE_CUDA_COMPILER_VERSION VERSION_GREATER_EQUAL 12.0)
            list(REMOVE_ITEM CMAKE_CUDA_ARCHITECTURES 10 11 20 30 35 37)
        endif()

        # sort the architectures
        list(SORT CMAKE_CUDA_ARCHITECTURES COMPARE NATURAL)

        # message(STATUS "CUDA NVCC Flags: ${CUDA_NVCC_FLAGS}")
        message(STATUS "CUDA Architectures: ${CMAKE_CUDA_ARCHITECTURES}")
        endif()
    endif()
endif()
if(CUDA_FOUND)
    include_directories(SYSTEM "${CMAKE_SOURCE_DIR}/third-party/nvfbc")
    list(APPEND PLATFORM_TARGET_FILES
            "${CMAKE_SOURCE_DIR}/src/platform/linux/cuda.h"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/cuda.cu"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/cuda.cpp"
            "${CMAKE_SOURCE_DIR}/third-party/nvfbc/NvFBC.h")

    add_compile_definitions(SUNSHINE_BUILD_CUDA)
endif()

# NVENC SDK headers: the encoder option tables in video.cpp consume their
# enums on every platform, though only Windows links the SDK itself. Pick the
# newest pinned API line that is present.
foreach(_nvenc_sdk IN ITEMS 1301 1300 1200 1100)
    if(EXISTS "${CMAKE_SOURCE_DIR}/third-party/nvenc-headers/${_nvenc_sdk}/include/ffnvcodec/nvEncodeAPI.h")
        include_directories(SYSTEM "${CMAKE_SOURCE_DIR}/third-party/nvenc-headers/${_nvenc_sdk}/include")
        break()
    endif()
endforeach()

# Frame budget guard report. src/nvenc/*.cpp is otherwise globbed on Windows only,
# but frame_budget.cpp deliberately carries no NVENC SDK dependency and the shared
# confighttp.cpp getConfig() calls get_frame_budget_report() on every platform, so
# build it here to satisfy that link. Nothing publishes a report on Linux (no
# native nvenc session), so the config API simply omits the block.
list(APPEND PLATFORM_TARGET_FILES
        "${CMAKE_SOURCE_DIR}/src/nvenc/frame_budget.h"
        "${CMAKE_SOURCE_DIR}/src/nvenc/frame_budget.cpp")

# Native NVENC encoder: the same SDK the Windows build links, reached through dlopen on Linux so a
# machine without the NVIDIA driver still builds. It lives in src/nvenc/linux/ because the CUDA
# input surface has nothing in common with the D3D11 one.
list(APPEND PLATFORM_TARGET_FILES
        "${CMAKE_SOURCE_DIR}/src/nvenc/common_impl/nvenc_base.h"
        "${CMAKE_SOURCE_DIR}/src/nvenc/common_impl/nvenc_base.cpp"
        "${CMAKE_SOURCE_DIR}/src/nvenc/common_impl/nvenc_utils.h"
        "${CMAKE_SOURCE_DIR}/src/nvenc/common_impl/nvenc_utils.cpp"
        "${CMAKE_SOURCE_DIR}/src/nvenc/linux/nvenc_cuda.h"
        "${CMAKE_SOURCE_DIR}/src/nvenc/linux/nvenc_cuda.cpp"
        "${CMAKE_SOURCE_DIR}/src/nvenc/linux/nvenc_device.h"
        "${CMAKE_SOURCE_DIR}/src/nvenc/linux/nvenc_device.cpp")

# drm
if(${SUNSHINE_ENABLE_DRM})
    find_package(LIBDRM)
    find_package(LIBCAP)
else()
    set(LIBDRM_FOUND OFF)
    set(LIBCAP_FOUND OFF)
endif()
if(LIBDRM_FOUND AND LIBCAP_FOUND)
    add_compile_definitions(SUNSHINE_BUILD_DRM)
    include_directories(SYSTEM ${LIBDRM_INCLUDE_DIRS} ${LIBCAP_INCLUDE_DIRS})
    list(APPEND PLATFORM_LIBRARIES ${LIBDRM_LIBRARIES} ${LIBCAP_LIBRARIES})
    list(APPEND PLATFORM_TARGET_FILES
            "${CMAKE_SOURCE_DIR}/src/platform/linux/kmsgrab.cpp")
    list(APPEND SUNSHINE_DEFINITIONS EGL_NO_X11=1)
elseif(NOT LIBDRM_FOUND)
    message(WARNING "Missing libdrm")
elseif(NOT LIBDRM_FOUND)
    message(WARNING "Missing libcap")
endif()

# evdev
include(dependencies/libevdev_Sunshine)

# vaapi
if(${SUNSHINE_ENABLE_VAAPI})
    find_package(Libva)
else()
    set(LIBVA_FOUND OFF)
endif()
if(LIBVA_FOUND)
    add_compile_definitions(SUNSHINE_BUILD_VAAPI)
    include_directories(SYSTEM ${LIBVA_INCLUDE_DIR})
    list(APPEND PLATFORM_LIBRARIES ${LIBVA_LIBRARIES} ${LIBVA_DRM_LIBRARIES})
    list(APPEND PLATFORM_TARGET_FILES
            "${CMAKE_SOURCE_DIR}/src/platform/linux/vaapi.h"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/vaapi.cpp")
endif()

# wayland
if(${SUNSHINE_ENABLE_WAYLAND})
    find_package(Wayland)
else()
    set(WAYLAND_FOUND OFF)
endif()
if(WAYLAND_FOUND)
    add_compile_definitions(SUNSHINE_BUILD_WAYLAND)

    if(NOT SUNSHINE_SYSTEM_WAYLAND_PROTOCOLS)
        set(WAYLAND_PROTOCOLS_DIR "${CMAKE_SOURCE_DIR}/third-party/wayland-protocols")
    else()
        pkg_get_variable(WAYLAND_PROTOCOLS_DIR wayland-protocols pkgdatadir)
        pkg_check_modules(WAYLAND_PROTOCOLS wayland-protocols REQUIRED)
    endif()

    GEN_WAYLAND("${WAYLAND_PROTOCOLS_DIR}" "unstable/xdg-output" xdg-output-unstable-v1)
    GEN_WAYLAND("${CMAKE_SOURCE_DIR}/third-party/wlr-protocols" "unstable" wlr-export-dmabuf-unstable-v1)
    # Foreground-window tracking (src/platform/linux/foreground_app.cpp)
    GEN_WAYLAND("${CMAKE_SOURCE_DIR}/third-party/wlr-protocols" "unstable" wlr-foreign-toplevel-management-unstable-v1)
    # Clipboard text + images (src/platform/linux/clipboard_data.cpp): Plasma 6 and
    # other compositors expose the standardized data-control protocol.
    GEN_WAYLAND("${WAYLAND_PROTOCOLS_DIR}" "staging/ext-data-control" ext-data-control-v1)

    include_directories(
            SYSTEM
            ${WAYLAND_INCLUDE_DIRS}
            ${CMAKE_BINARY_DIR}/generated-src
    )

    list(APPEND PLATFORM_LIBRARIES ${WAYLAND_LIBRARIES})
    list(APPEND PLATFORM_TARGET_FILES
            "${CMAKE_SOURCE_DIR}/src/platform/linux/wlgrab.cpp"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/wayland.h"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/wayland.cpp")
endif()

# x11
if(${SUNSHINE_ENABLE_X11})
    find_package(X11)
else()
    set(X11_FOUND OFF)
endif()
if(X11_FOUND)
    add_compile_definitions(SUNSHINE_BUILD_X11)
    include_directories(SYSTEM ${X11_INCLUDE_DIR})
    list(APPEND PLATFORM_LIBRARIES ${X11_LIBRARIES})
    list(APPEND PLATFORM_TARGET_FILES
            "${CMAKE_SOURCE_DIR}/src/platform/linux/x11grab.h"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/x11grab.cpp"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/x11_window_lookup.h"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/x11_window_lookup.cpp"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/x11_output_lookup.h"
            "${CMAKE_SOURCE_DIR}/src/platform/linux/x11_output_lookup.cpp")

    # RandR lives in its own library: capture needs only core X11, while display
    # configuration needs the extension. Absent RandR, Sunshine keeps capturing
    # and reports no display-management backend, which is the honest answer.
    if(X11_Xrandr_FOUND)
        add_compile_definitions(SUNSHINE_BUILD_XRANDR)
        list(APPEND PLATFORM_LIBRARIES ${X11_Xrandr_LIB})
        list(APPEND PLATFORM_TARGET_FILES
                "${CMAKE_SOURCE_DIR}/src/platform/linux/xrandr_display.h"
                "${CMAKE_SOURCE_DIR}/src/platform/linux/xrandr_display.cpp")
    endif()
endif()

if(NOT ${CUDA_FOUND}
        AND NOT ${WAYLAND_FOUND}
        AND NOT ${X11_FOUND}
        AND NOT (${LIBDRM_FOUND} AND ${LIBCAP_FOUND})
        AND NOT ${LIBVA_FOUND})
    message(FATAL_ERROR "Couldn't find either cuda, wayland, x11, (libdrm and libcap), or libva")
endif()

# tray icon
# The pinned third-party/tray implements Linux via Qt + libnotify
# (src/tray_linux.cpp); link it as its tray::tray target like upstream does.
if(${SUNSHINE_ENABLE_TRAY})
    pkg_check_modules(LIBNOTIFY libnotify)
    if(NOT LIBNOTIFY_FOUND)
        set(SUNSHINE_TRAY 0)
        message(WARNING "Missing libnotify, disabling tray icon")
        message(STATUS "LIBNOTIFY_FOUND: ${LIBNOTIFY_FOUND}")
    else()
        include_directories(SYSTEM ${LIBNOTIFY_INCLUDE_DIRS})
        link_directories(${LIBNOTIFY_LIBRARY_DIRS})

        # Tray message boxes (QMessageBox) need Widgets linked into sunshine,
        # but the tray target links Qt PRIVATE and a second find_package(Qt6)
        # in any scope breaks Qt6's config file - resolve Qt6Widgets through
        # pkg-config instead.
        pkg_check_modules(QT6WIDGETS QUIET Qt6Widgets)
        if(QT6WIDGETS_FOUND)
            include_directories(SYSTEM ${QT6WIDGETS_INCLUDE_DIRS})
            link_directories(${QT6WIDGETS_LIBRARY_DIRS})
            list(APPEND PLATFORM_LIBRARIES ${QT6WIDGETS_LIBRARIES})
        endif()
        add_subdirectory("${CMAKE_SOURCE_DIR}/third-party/tray")
        list(APPEND SUNSHINE_EXTERNAL_LIBRARIES tray::tray)
    endif()
else()
    set(SUNSHINE_TRAY 0)
    message(STATUS "Tray icon disabled")
endif()

if(${SUNSHINE_ENABLE_TRAY} AND ${SUNSHINE_TRAY} EQUAL 0 AND SUNSHINE_REQUIRE_TRAY)
    message(FATAL_ERROR "Tray icon is required")
endif()

if(${SUNSHINE_USE_LEGACY_INPUT})  # TODO: Remove this legacy option after the next stable release
    list(APPEND PLATFORM_TARGET_FILES "${CMAKE_SOURCE_DIR}/src/platform/linux/input/legacy_input.cpp")
else()
    # These need to be set before adding the inputtino subdirectory in order for them to be picked up
    set(LIBEVDEV_CUSTOM_INCLUDE_DIR "${EVDEV_INCLUDE_DIR}")
    set(LIBEVDEV_CUSTOM_LIBRARY "${EVDEV_LIBRARY}")

    add_subdirectory("${CMAKE_SOURCE_DIR}/third-party/inputtino")
    list(APPEND SUNSHINE_EXTERNAL_LIBRARIES inputtino::libinputtino)
    file(GLOB_RECURSE INPUTTINO_SOURCES
            ${CMAKE_SOURCE_DIR}/src/platform/linux/input/inputtino*.h
            ${CMAKE_SOURCE_DIR}/src/platform/linux/input/inputtino*.cpp)
    list(APPEND PLATFORM_TARGET_FILES ${INPUTTINO_SOURCES})

    # The client-touch to contact translation is header-only so that it can be unit tested
    # without a uinput device (it does not match the inputtino* glob above).
    list(APPEND PLATFORM_TARGET_FILES "${CMAKE_SOURCE_DIR}/src/platform/linux/input/touch_plan.h")

    # build libevdev before the libinputtino target
    if(EXTERNAL_PROJECT_LIBEVDEV_USED)
        add_dependencies(libinputtino libevdev)
    endif()
endif()

list(APPEND PLATFORM_TARGET_FILES
        "${CMAKE_SOURCE_DIR}/src/platform/linux/publish.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/graphics.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/graphics.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/misc.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/misc.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/audio.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/away_mode.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/display_device.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/foreground_app.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/foreground_app.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/kwin_input_device.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/kwin_input_device.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/compositor_output.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/compositor_output.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/display_backend.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/kscreen_modes.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/kscreen_backend.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/kscreen_backend.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/niri_ipc.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/niri_ipc.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/mutter_display.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/mutter_display.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/wlr_randr.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/wlr_randr.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/vdd_edid.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/vdd_edid.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/vdd_instances.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/vdd_instances.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/vdd_primary_plan.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/system_load_linux.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/drm_hdr_probe.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/drm_hdr_probe.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/frame_pacing.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/frame_pacing.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_paths.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_screencast.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_screencast.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_token.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_token.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_capture.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_display.h"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_capture.cpp"
        "${CMAKE_SOURCE_DIR}/src/platform/linux/portal_display.cpp"
        "${CMAKE_SOURCE_DIR}/third-party/glad/src/egl.c"
        "${CMAKE_SOURCE_DIR}/third-party/glad/src/gl.c"
        "${CMAKE_SOURCE_DIR}/third-party/glad/include/EGL/eglplatform.h"
        "${CMAKE_SOURCE_DIR}/third-party/glad/include/KHR/khrplatform.h"
        "${CMAKE_SOURCE_DIR}/third-party/glad/include/glad/gl.h"
        "${CMAKE_SOURCE_DIR}/third-party/glad/include/glad/egl.h")

# Session-bus access (sd-bus). Optional, and everything that needs it degrades
# to an inert implementation rather than failing to build:
#   - the host-side clipboard provider (klipper text, and images over Wayland)
#   - GNOME's display configuration (org.gnome.Mutter.DisplayConfig)
#   - the KDE/Wayland foreground-window producers in foreground_app.cpp
# PipeWire consumes the portal's ScreenCast stream; without it the Wayland window path stays off.
pkg_check_modules(PIPEWIRE libpipewire-0.3)
if(PIPEWIRE_FOUND)
    list(APPEND PLATFORM_LIBRARIES ${PIPEWIRE_LIBRARIES})
    include_directories(SYSTEM ${PIPEWIRE_INCLUDE_DIRS})
    add_compile_definitions(SUNSHINE_HAVE_PIPEWIRE)
else()
    message(STATUS "libpipewire not found - portal ScreenCast frame consumption disabled")
endif()

pkg_check_modules(LIBSYSTEMD libsystemd)
if(LIBSYSTEMD_FOUND)
    list(APPEND PLATFORM_LIBRARIES ${LIBSYSTEMD_LIBRARIES})
    include_directories(SYSTEM ${LIBSYSTEMD_INCLUDE_DIRS})
    add_compile_definitions(SUNSHINE_HAVE_SDBUS)
    list(APPEND PLATFORM_TARGET_FILES
            "${CMAKE_SOURCE_DIR}/src/clipboard_host.h"
            "${CMAKE_SOURCE_DIR}/src/clipboard_host.cpp")
    # The text half rides klipper's D-Bus strings; images need the compositor's
    # data-control protocol, so that half only exists in Wayland builds.
    if(WAYLAND_FOUND)
        list(APPEND PLATFORM_TARGET_FILES
                "${CMAKE_SOURCE_DIR}/src/platform/linux/clipboard_data.h"
                "${CMAKE_SOURCE_DIR}/src/platform/linux/clipboard_data.cpp"
                "${CMAKE_SOURCE_DIR}/src/platform/linux/clipboard_mime.h")
    endif()
    add_compile_definitions(SUNSHINE_CLIPBOARD_HOST)
else()
    message(STATUS "libsystemd not found - session-bus features disabled (clipboard sync, GNOME display config, KDE foreground detection)")
endif()

# AI API key persistence through the Secret Service (KWallet / gnome-keyring).
# Optional: without it the credential stays environment-only, as before.
pkg_check_modules(LIBSECRET libsecret-1)
if(LIBSECRET_FOUND)
    list(APPEND PLATFORM_LIBRARIES ${LIBSECRET_LIBRARIES})
    include_directories(SYSTEM ${LIBSECRET_INCLUDE_DIRS})
    link_directories(${LIBSECRET_LIBRARY_DIRS})
    add_compile_definitions(SUNSHINE_BUILD_LIBSECRET)
    message(STATUS "libsecret ${LIBSECRET_VERSION} found - LLM API key stored in the keyring")
else()
    message(STATUS "libsecret not found - LLM API key stays environment-only")
endif()

# WebP decoding for the store front's art (Windows asks the WIC codec and falls
# back to the bundled libwebp; there is no WIC here, so libwebp decodes it and
# stb_image handles everything else). Optional: without it only WebP art fails
# to decode, the build and the rest of the art pipeline stay intact.
pkg_check_modules(LIBWEBP libwebp)
if(LIBWEBP_FOUND)
    list(APPEND PLATFORM_LIBRARIES ${LIBWEBP_LIBRARIES})
    include_directories(SYSTEM ${LIBWEBP_INCLUDE_DIRS})
    link_directories(${LIBWEBP_LIBRARY_DIRS})
    add_compile_definitions(SUNSHINE_HAVE_LIBWEBP)
    message(STATUS "libwebp ${LIBWEBP_VERSION} found - store front art decodes WebP")
else()
    message(STATUS "libwebp not found - store front WebP art will not decode")
endif()

list(APPEND PLATFORM_LIBRARIES
        dl
        pulse
        pulse-simple)

include_directories(
        SYSTEM
        "${CMAKE_SOURCE_DIR}/third-party/glad/include")
