# windows specific packaging

# Fetch driver dependencies (downloads at configure time)
include(${CMAKE_MODULE_PATH}/packaging/FetchDriverDeps.cmake)

# Every driver the fetcher can download must have a reviewed license text. The
# manifest pins the version variables selected above, so a pin bump without a
# matching license review stops the configure step before packaging.
# Source: cmake-install-20261117; cmake-cpack-archive-20261117.
find_package(Python3 COMPONENTS Interpreter QUIET)
if(NOT Python3_Interpreter_FOUND)
  message(FATAL_ERROR
    "Python 3 is required to verify third-party license texts before packaging")
endif()
set(_third_party_license_pins
    VIGEMBUS_VERSION VIGEMBUS_ASSET_NAME
    USBIP_VERSION USBIP_ASSET_NAME
    NEFCON_VERSION
    VDD_DRIVER_VERSION VDD_WIN10_DRIVER_VERSION
    VDD_DRIVER_ASSET_NAME VDD_WIN10_DRIVER_ASSET_NAME
    VMOUSE_DRIVER_VERSION VMOUSE_PUBLIC_REPO)
set(_third_party_license_pin_args)
foreach(_third_party_license_pin IN LISTS _third_party_license_pins)
  list(APPEND _third_party_license_pin_args
       --pin "${_third_party_license_pin}=${${_third_party_license_pin}}")
endforeach()
execute_process(
  COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/ci/check-third-party-licenses.py"
          --root "${CMAKE_SOURCE_DIR}"
          ${_third_party_license_pin_args}
  RESULT_VARIABLE _third_party_license_status
  OUTPUT_VARIABLE _third_party_license_output
  ERROR_VARIABLE _third_party_license_error)
if(NOT _third_party_license_status EQUAL 0)
  string(STRIP "${_third_party_license_output}${_third_party_license_error}"
         _third_party_license_message)
  message(FATAL_ERROR
    "Third-party license verification failed:\n${_third_party_license_message}")
endif()

# License texts for the third-party binaries in this package. The Inno installer
# copies the staging tree and the CPack ZIP is built from it, so both packages
# carry the same files.
install(DIRECTORY "${CMAKE_SOURCE_DIR}/third_party/licenses/"
        DESTINATION "licenses"
        COMPONENT application)
install(FILES "${CMAKE_SOURCE_DIR}/NOTICE"
              "${CMAKE_SOURCE_DIR}/LICENSE"
        DESTINATION "."
        COMPONENT application)

install(TARGETS sunshine RUNTIME DESTINATION "." COMPONENT application)
configure_file("${CMAKE_MODULE_PATH}/packaging/verify-strict-easytier-package.cmake.in"
    "${CMAKE_BINARY_DIR}/verify-strict-easytier-package.cmake" @ONLY)
if(SUNSHINE_BUNDLED_STRICT_EASYTIER)
  install(FILES "${SUNSHINE_STRICT_EASYTIER_DIR}/easytier-core.exe"
                "${SUNSHINE_STRICT_EASYTIER_DIR}/wintun.dll"
          DESTINATION "tools/EasyTier-Strict" COMPONENT application)
  install(FILES ${SUNSHINE_STRICT_EASYTIER_LICENSES}
          DESTINATION "licenses/easytier-strict" COMPONENT application)
endif()
install(FILES "${sunshine_webp_SOURCE_DIR}/COPYING"
        DESTINATION "licenses/libwebp" RENAME "LICENSE.txt" COMPONENT application)
install(FILES "${sunshine_webp_SOURCE_DIR}/PATENTS"
        DESTINATION "licenses/libwebp" RENAME "PATENTS.txt" COMPONENT application)
set(SUNSHINE_MAT_CAPTURE_AVAILABLE 0)
if (TARGET sunshine_mat_capture)
  set(SUNSHINE_MAT_CAPTURE_AVAILABLE 1)
  install(FILES "${MAT_CAPTURE_BUILD}/sunshine-plugin-mat-capture.exe"
          DESTINATION "tools/mat-capture" COMPONENT application)
  configure_file("${CMAKE_SOURCE_DIR}/cmake/packaging/install_mat_capture.cmake.in"
      "${CMAKE_BINARY_DIR}/install_mat_capture.cmake" @ONLY)
  install(SCRIPT "${CMAKE_BINARY_DIR}/install_mat_capture.cmake" COMPONENT application)
  install(FILES "${MAT_CAPTURE_BUILD}/_deps/minhook-src/LICENSE.txt"
      DESTINATION "tools/mat-capture" RENAME LICENSE.MinHook.txt COMPONENT application)
endif ()

# The first-party adapter is optional at process startup. Its MSVC runtime is
# deliberately not bundled; the Control Panel reports when the system runtime
# must be installed by the user.
if (TARGET sunshine_rtx_video_adapter)
  install(FILES "${RTX_VIDEO_ADAPTER_DLL}"
          DESTINATION "tools/hdr_enhanced/nvidia_rtx_video"
          COMPONENT application)
endif ()
install(FILES "${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/rtx_hdr/adapter/THIRD_PARTY_NOTICES.md"
        DESTINATION "tools/hdr_enhanced/nvidia_rtx_video"
        RENAME "RTX_VIDEO_THIRD_PARTY_NOTICES.md"
        COMPONENT application)
install(FILES "${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/rtx_hdr/README.md"
        DESTINATION "tools/hdr_enhanced/nvidia_rtx_video"
        COMPONENT application)

# The DLSS NR adapter ships first-party; the NVIDIA runtime DLL must be
# imported by the user and is never part of the package.
if (TARGET sunshine_dlssnr_adapter)
  install(FILES "${DLSSNR_ADAPTER_DLL}"
          "${_dlssnr_build}/NVIDIA-DLSS-LICENSE.txt"
          "${_dlssnr_source}/NVIDIA-OPTICAL-FLOW-NOTICES.txt"
          DESTINATION "tools/hdr_enhanced/nvidia_dlssnr"
          COMPONENT application)
endif ()


# Hardening: include zlib1.dll (loaded via LoadLibrary() in openssl's libcrypto.a)
install(FILES "${ZLIB}" DESTINATION "." COMPONENT application)

# Adding tools
install(TARGETS dxgi-info RUNTIME DESTINATION "tools" COMPONENT dxgi)
install(TARGETS audio-info RUNTIME DESTINATION "tools" COMPONENT audio)

# Mandatory tools
install(TARGETS sunshinesvc RUNTIME DESTINATION "tools" COMPONENT application)
install(TARGETS qiin-tabtip RUNTIME DESTINATION "tools" COMPONENT application)
install(TARGETS alkaidlab_pyrowave_probe RUNTIME DESTINATION "tools" COMPONENT application)
# The host runs the probe next to its own executable: a targeted build of sunshine must produce
# the tool as well, or the probe cannot start and PyroWave stays unavailable in that build.
add_dependencies(sunshine alkaidlab_pyrowave_probe)

# The touch application command uses this host-owned protocol launcher. It is
# published from tools/sparxie-launch when the Windows SDK build has dotnet.
if(TARGET sparxie-launch-publish)
  add_dependencies(sunshine sparxie-launch-publish)
  install(DIRECTORY "${SPARXIE_LAUNCH_PUBLISH_DIR}/"
          DESTINATION "tools"
          COMPONENT application)
endif()

# Shared tool: nefconw.exe (used by VDD and vmouse install scripts)
install(FILES "${NEFCON_DRIVER_DIR}/nefconw.exe"
        DESTINATION "tools"
        COMPONENT application)

# Mandatory scripts
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/service/"
        DESTINATION "scripts"
        COMPONENT assets)
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/migration/"
        DESTINATION "scripts"
        COMPONENT assets)
# Portable initialization and uninstall scripts and language files
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/install_portable.bat"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/start_portable.bat"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/start_sunshine.vbs"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/启动说明.txt"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/Startup Guide.txt"
        DESTINATION "."
        COMPONENT application)
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/uninstall_portable.bat"
        DESTINATION "."
        COMPONENT application)
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/portable-autostart.ps1"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/prepare-portable-launch.ps1"
        DESTINATION "scripts"
        COMPONENT application)
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/shell/remove-shell-menus.ps1"
        DESTINATION "scripts"
        COMPONENT application)
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/languages/"
        DESTINATION "scripts/languages"
        COMPONENT application)
# add sunshine environment to PATH
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/path/"
        DESTINATION "scripts"
        COMPONENT assets)
# Configurable options for the service
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/autostart/"
        DESTINATION "scripts"
        COMPONENT autostart)

# scripts
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/firewall/"
        DESTINATION "scripts"
        COMPONENT firewall)
set(GENERATED_GAMEPAD_INSTALL_SCRIPT "${CMAKE_BINARY_DIR}/generated/install-gamepad.bat")
configure_file(
        "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/gamepad/install-gamepad.bat.in"
        "${GENERATED_GAMEPAD_INSTALL_SCRIPT}"
        @ONLY)
install(FILES "${GENERATED_GAMEPAD_INSTALL_SCRIPT}"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/gamepad/uninstall-gamepad.bat"
        DESTINATION "scripts"
        COMPONENT gamepad)
if(VIGEMBUS_AVAILABLE)
  install(FILES "${VIGEMBUS_INSTALLER}"
          DESTINATION "scripts/gamepad"
          COMPONENT gamepad)
endif()
set(GENERATED_USBIP_INSTALL_SCRIPT "${CMAKE_BINARY_DIR}/generated/install-usbip.bat")
configure_file(
        "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/usbip/install-usbip.bat.in"
        "${GENERATED_USBIP_INSTALL_SCRIPT}"
        @ONLY)
install(FILES "${GENERATED_USBIP_INSTALL_SCRIPT}"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/usbip/usbip-package.ps1"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/usbip/usbip-package-functions.psm1"
        DESTINATION "scripts"
        COMPONENT usbip)
# The root-hub guard is always installed (the assets component), not with the USB/IP component: the Panel runs it around its
# own runtime install of usbip-win2 too (issue #1272), and the recovery steps name it.
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/usbip/usbip-package-ownership.psm1"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/usbip/usbip-roothub-guard.ps1"
        DESTINATION "scripts"
        COMPONENT assets)
install(FILES "${CMAKE_SOURCE_DIR}/third_party/licenses/usbip-win2/LICENSE"
        DESTINATION "licenses/usbip-win2" COMPONENT usbip)
if(USBIP_AVAILABLE)
  install(DIRECTORY "${USBIP_PAYLOAD_DIR}/"
          DESTINATION "scripts/usbip"
          COMPONENT usbip)
endif()
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vsink/"
        DESTINATION "scripts"
        COMPONENT vsink)
# VDD: scripts & shared config from source tree, driver binaries from download cache
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vdd/install-vdd.bat"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vdd/vdd-device-helper.ps1"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vdd/uninstall-vdd.bat"
        DESTINATION "scripts"
        COMPONENT vdd)
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vdd/driver/vdd_settings.xml"
        DESTINATION "scripts/driver"
        COMPONENT vdd)
if(VDD_DRIVER_AVAILABLE)
  install(FILES "${VDD_DRIVER_DIR}/ZakoVDD.dll"
                "${VDD_DRIVER_DIR}/ZakoVDD.inf"
                "${VDD_DRIVER_DIR}/zakovdd.cat"
                "${VDD_DRIVER_DIR}/ZakoVDD.cer"
          DESTINATION "scripts/driver/latest"
          COMPONENT vdd)
endif()
if(VDD_WIN10_DRIVER_AVAILABLE)
  install(FILES "${VDD_WIN10_DRIVER_DIR}/ZakoVDD.dll"
                "${VDD_WIN10_DRIVER_DIR}/ZakoVDD.inf"
                "${VDD_WIN10_DRIVER_DIR}/zakovdd.cat"
                "${VDD_WIN10_DRIVER_DIR}/ZakoVDD.cer"
          DESTINATION "scripts/driver/win10"
          COMPONENT vdd)
endif()

# Vulkan HDR WSI compatibility layer shipped by newer ZakoVDD releases.
# Keep these files out of global Vulkan registry state at install time;
# Sunshine registers the manifest only while an HDR VDD session is active.
set(VDD_VULKAN_HDR_FILES
    "${VDD_DRIVER_DIR}/zako_vulkan_hdr_bridge.dll"
    "${VDD_DRIVER_DIR}/VkLayer_zako_virtual_hdr.json"
    "${VDD_DRIVER_DIR}/vulkan_hdr_probe.exe")
set(VDD_VULKAN_HDR_AVAILABLE TRUE)
foreach(VDD_VULKAN_HDR_FILE IN LISTS VDD_VULKAN_HDR_FILES)
  if(NOT EXISTS "${VDD_VULKAN_HDR_FILE}")
    set(VDD_VULKAN_HDR_AVAILABLE FALSE)
  endif()
endforeach()
if(VDD_VULKAN_HDR_AVAILABLE)
  install(FILES ${VDD_VULKAN_HDR_FILES}
          DESTINATION "tools/vulkan_hdr"
          COMPONENT vdd)
  file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tools/vulkan_hdr")
  file(COPY ${VDD_VULKAN_HDR_FILES}
       DESTINATION "${CMAKE_BINARY_DIR}/tools/vulkan_hdr")
else()
  message(STATUS "Zako Vulkan HDR bridge artifacts are not present in the selected VDD package")
endif()

# vmouse: scripts from source tree, driver binaries + cert from download cache
install(FILES "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vmouse/install-vmouse.bat"
              "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/vmouse/uninstall-vmouse.bat"
        DESTINATION "scripts/vmouse"
        COMPONENT assets)
if(VMOUSE_DRIVER_AVAILABLE)
  install(FILES "${VMOUSE_DRIVER_DIR}/ZakoVirtualMouse.dll"
                "${VMOUSE_DRIVER_DIR}/ZakoVirtualMouse.inf"
                "${VMOUSE_DRIVER_DIR}/ZakoVirtualMouse.cat"
                "${VMOUSE_DRIVER_DIR}/ZakoVirtualMouse.cer"
          DESTINATION "scripts/vmouse/driver"
          COMPONENT assets)
endif()

install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/misc/helper/"
        DESTINATION "tools"
        COMPONENT assets)
install(FILES "${CMAKE_SOURCE_DIR}/tools/driver-reboot-check.ps1"
        DESTINATION "tools"
        COMPONENT assets)
install(FILES "${CMAKE_SOURCE_DIR}/tools/usbip-win2-root.ps1"
        DESTINATION "tools"
        COMPONENT assets)

# Sunshine assets
install(DIRECTORY "${SUNSHINE_SOURCE_ASSETS_DIR}/windows/assets/"
        DESTINATION "${SUNSHINE_ASSETS_DIR}"
        COMPONENT assets)

# Uninstalled assets are tracked by the shared assets build target.

set(CPACK_PACKAGE_ICON "${CMAKE_SOURCE_DIR}\\\\assets\\\\brand\\\\sunshine.ico")

# The name of the directory that will be created in C:/Program files/
set(CPACK_PACKAGE_INSTALL_DIRECTORY "${CPACK_PACKAGE_NAME}")

# Setting components groups and dependencies
set(CPACK_COMPONENT_GROUP_CORE_EXPANDED true)
set(CPACK_COMPONENT_GROUP_SCRIPTS_EXPANDED true)

# sunshine binary
set(CPACK_COMPONENT_APPLICATION_DISPLAY_NAME "${CMAKE_PROJECT_NAME}")
set(CPACK_COMPONENT_APPLICATION_DESCRIPTION "${CMAKE_PROJECT_NAME} main application and required components.")
set(CPACK_COMPONENT_APPLICATION_GROUP "Core")
set(CPACK_COMPONENT_APPLICATION_REQUIRED true)
set(CPACK_COMPONENT_APPLICATION_DEPENDS "assets;gui")

# Virtual Display Driver
set(CPACK_COMPONENT_VDD_DISPLAY_NAME "Zako Display Driver")
set(CPACK_COMPONENT_VDD_DESCRIPTION "支持HDR的虚拟显示器驱动安装")
set(CPACK_COMPONENT_VDD_GROUP "Core")



# service auto-start script
set(CPACK_COMPONENT_AUTOSTART_DISPLAY_NAME "Launch on Startup")
set(CPACK_COMPONENT_AUTOSTART_DESCRIPTION "If enabled, launches Sunshine automatically on system startup.")
set(CPACK_COMPONENT_AUTOSTART_GROUP "Core")

# assets
set(CPACK_COMPONENT_ASSETS_DISPLAY_NAME "Required Assets")
set(CPACK_COMPONENT_ASSETS_DESCRIPTION "Shaders, default box art, and web UI.")
set(CPACK_COMPONENT_ASSETS_GROUP "Core")
set(CPACK_COMPONENT_ASSETS_REQUIRED true)

# Windows user-session agent and tray owner
set(CPACK_COMPONENT_GUI_DISPLAY_NAME "Sunshine GUI and Tray Agent")
set(CPACK_COMPONENT_GUI_DESCRIPTION "Required Windows tray, pairing UI, and user-session services.")
set(CPACK_COMPONENT_GUI_GROUP "Core")
set(CPACK_COMPONENT_GUI_REQUIRED true)

# audio tool
set(CPACK_COMPONENT_AUDIO_DISPLAY_NAME "audio-info")
set(CPACK_COMPONENT_AUDIO_DESCRIPTION "CLI tool providing information about sound devices.")
set(CPACK_COMPONENT_AUDIO_GROUP "Tools")

# display tool
set(CPACK_COMPONENT_DXGI_DISPLAY_NAME "dxgi-info")
set(CPACK_COMPONENT_DXGI_DESCRIPTION "CLI tool providing information about graphics cards and displays.")
set(CPACK_COMPONENT_DXGI_GROUP "Tools")

# superCmds
set(CPACK_COMPONENT_SUPERCMD_DISPLAY_NAME "super-cmd")
set(CPACK_COMPONENT_SUPERCMD_DESCRIPTION "Commands that can running on host.")
set(CPACK_COMPONENT_SUPERCMD_GROUP "Tools")

# firewall scripts
set(CPACK_COMPONENT_FIREWALL_DISPLAY_NAME "Add Firewall Exclusions")
set(CPACK_COMPONENT_FIREWALL_DESCRIPTION "Scripts to enable or disable firewall rules.")
set(CPACK_COMPONENT_FIREWALL_GROUP "Scripts")

# gamepad scripts
set(CPACK_COMPONENT_GAMEPAD_DISPLAY_NAME "Virtual Gamepad")
set(CPACK_COMPONENT_GAMEPAD_DESCRIPTION "Scripts to install and uninstall Virtual Gamepad.")
set(CPACK_COMPONENT_GAMEPAD_GROUP "Scripts")

# include specific packaging
include(${CMAKE_MODULE_PATH}/packaging/windows_innosetup.cmake)
# Legacy NSIS/WiX (kept for reference, no longer used)
# include(${CMAKE_MODULE_PATH}/packaging/windows_nsis.cmake)
# include(${CMAKE_MODULE_PATH}/packaging/windows_wix.cmake)
