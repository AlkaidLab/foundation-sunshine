cmake_minimum_required(VERSION 3.25)
project(sparxie_host_tests LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(GTest REQUIRED)
find_package(Threads REQUIRED)
# The host platform layer downloads the launchers' art with libcurl and decodes
# WebP with libwebp off Windows, as the sunshine target does.
if(NOT WIN32)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(LIBWEBP libwebp)
  find_package(CURL REQUIRED)
  function(sparxie_link_host_platform target)
    target_link_libraries(${target} PRIVATE CURL::libcurl)
    if(LIBWEBP_FOUND)
      target_link_libraries(${target} PRIVATE ${LIBWEBP_LIBRARIES})
      target_include_directories(${target} SYSTEM PRIVATE ${LIBWEBP_INCLUDE_DIRS})
      target_compile_definitions(${target} PRIVATE SUNSHINE_HAVE_LIBWEBP)
    endif()
  endfunction()
endif()
if(WIN32)
  include(${CMAKE_CURRENT_LIST_DIR}/../../cmake/dependencies/webp_decoder.cmake)
  link_libraries(webpdecoder)
endif()
set(SPX_ROOT ${CMAKE_CURRENT_LIST_DIR}/../..)
add_executable(sparxie_unit_tests
  ${SPX_ROOT}/src/sparxie/model.cpp
  ${SPX_ROOT}/src/sparxie/stream_display.cpp
  ${SPX_ROOT}/src/sparxie/region.cpp
  ${SPX_ROOT}/src/sparxie/vendors.cpp
  ${SPX_ROOT}/src/sparxie/storefront.cpp
  ${SPX_ROOT}/src/sparxie/scan.cpp
  ${SPX_ROOT}/src/sparxie/store.cpp
  ${SPX_ROOT}/src/sparxie/sparxie_build.cpp
  ${SPX_ROOT}/src/sparxie/settings.cpp
  ${SPX_ROOT}/src/sparxie/hoyo_settings.cpp
  ${SPX_ROOT}/src/sparxie/zzz_extra.cpp
  ${SPX_ROOT}/src/sparxie/ini_settings.cpp
  ${SPX_ROOT}/src/sparxie/zzz_file.cpp
  ${SPX_ROOT}/src/sparxie/art.cpp
  ${SPX_ROOT}/src/sparxie/art_sources.cpp
  ${SPX_ROOT}/src/sparxie/icon_file.cpp
  ${SPX_ROOT}/src/sparxie/svg_path.cpp
  ${SPX_ROOT}/src/sparxie/host.cpp
  ${SPX_ROOT}/src/sparxie/host_refresh.cpp
  ${SPX_ROOT}/src/sparxie/platform.cpp
  ${SPX_ROOT}/src/sparxie/zip_extract.cpp
  ${SPX_ROOT}/src/sparxie/install.cpp
  ${SPX_ROOT}/src/sparxie/install_platform.cpp
  ${SPX_ROOT}/third-party/puff/puff.c
  ${CMAKE_CURRENT_LIST_DIR}/test_install.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_region.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_storefronts.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_vendors.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_scan.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_store.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_sparxie_generations.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_sparxie_contract.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_settings.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_hoyo_settings.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_game_boost.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_zzz_file.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_host.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_host_platform_linux.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_webp_decode_policy.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_http_body_reader.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_apps_types.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_edit_save.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_captured_gate.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_captured_real.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_badge.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_stream_display.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_windows_registry.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_art_sources.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_icon_file.cpp
  ${CMAKE_CURRENT_LIST_DIR}/test_cover_logo.cpp)
target_compile_definitions(sparxie_unit_tests PRIVATE SPARXIE_FIXTURES_DIR="${CMAKE_CURRENT_LIST_DIR}/fixtures")
target_include_directories(sparxie_unit_tests PRIVATE ${SPX_ROOT})
target_link_libraries(sparxie_unit_tests PRIVATE GTest::gtest GTest::gtest_main Threads::Threads)
include(GoogleTest)
gtest_discover_tests(sparxie_unit_tests)
if(WIN32)
  target_link_libraries(sparxie_unit_tests PRIVATE winhttp windowscodecs ole32 shell32 uuid advapi32)
else()
  sparxie_link_host_platform(sparxie_unit_tests)
endif()

add_executable(sparxie_real_install
  ${SPX_ROOT}/src/sparxie/model.cpp
  ${SPX_ROOT}/src/sparxie/stream_display.cpp
  ${SPX_ROOT}/src/sparxie/region.cpp
  ${SPX_ROOT}/src/sparxie/vendors.cpp
  ${SPX_ROOT}/src/sparxie/storefront.cpp
  ${SPX_ROOT}/src/sparxie/scan.cpp
  ${SPX_ROOT}/src/sparxie/store.cpp
  ${SPX_ROOT}/src/sparxie/sparxie_build.cpp
  ${SPX_ROOT}/src/sparxie/settings.cpp
  ${SPX_ROOT}/src/sparxie/hoyo_settings.cpp
  ${SPX_ROOT}/src/sparxie/zzz_extra.cpp
  ${SPX_ROOT}/src/sparxie/ini_settings.cpp
  ${SPX_ROOT}/src/sparxie/zzz_file.cpp
  ${SPX_ROOT}/src/sparxie/art.cpp
  ${SPX_ROOT}/src/sparxie/art_sources.cpp
  ${SPX_ROOT}/src/sparxie/icon_file.cpp
  ${SPX_ROOT}/src/sparxie/svg_path.cpp
  ${SPX_ROOT}/src/sparxie/host.cpp
  ${SPX_ROOT}/src/sparxie/host_refresh.cpp
  ${SPX_ROOT}/src/sparxie/platform.cpp
  ${SPX_ROOT}/src/sparxie/zip_extract.cpp
  ${SPX_ROOT}/src/sparxie/install.cpp
  ${SPX_ROOT}/src/sparxie/install_platform.cpp
  ${SPX_ROOT}/third-party/puff/puff.c
  ${CMAKE_CURRENT_LIST_DIR}/real_install.cpp)
target_include_directories(sparxie_real_install PRIVATE ${SPX_ROOT})
target_link_libraries(sparxie_real_install PRIVATE Threads::Threads)
if(WIN32)
  target_link_libraries(sparxie_real_install PRIVATE winhttp windowscodecs ole32 shell32 uuid advapi32)
else()
  sparxie_link_host_platform(sparxie_real_install)
endif()

# Writes the host's own answers for the three titles to JSON, for the Web UI tests and the private harness (see dump_ui_fixtures.cpp)
add_executable(sparxie_ui_fixtures
  ${SPX_ROOT}/src/sparxie/model.cpp
  ${SPX_ROOT}/src/sparxie/stream_display.cpp
  ${SPX_ROOT}/src/sparxie/region.cpp
  ${SPX_ROOT}/src/sparxie/vendors.cpp
  ${SPX_ROOT}/src/sparxie/storefront.cpp
  ${SPX_ROOT}/src/sparxie/scan.cpp
  ${SPX_ROOT}/src/sparxie/store.cpp
  ${SPX_ROOT}/src/sparxie/sparxie_build.cpp
  ${SPX_ROOT}/src/sparxie/settings.cpp
  ${SPX_ROOT}/src/sparxie/hoyo_settings.cpp
  ${SPX_ROOT}/src/sparxie/zzz_extra.cpp
  ${SPX_ROOT}/src/sparxie/ini_settings.cpp
  ${SPX_ROOT}/src/sparxie/zzz_file.cpp
  ${SPX_ROOT}/src/sparxie/art.cpp
  ${SPX_ROOT}/src/sparxie/art_sources.cpp
  ${SPX_ROOT}/src/sparxie/icon_file.cpp
  ${SPX_ROOT}/src/sparxie/svg_path.cpp
  ${SPX_ROOT}/src/sparxie/host.cpp
  ${SPX_ROOT}/src/sparxie/host_refresh.cpp
  ${SPX_ROOT}/src/sparxie/platform.cpp
  ${SPX_ROOT}/src/sparxie/zip_extract.cpp
  ${SPX_ROOT}/src/sparxie/install.cpp
  ${SPX_ROOT}/src/sparxie/install_platform.cpp
  ${SPX_ROOT}/third-party/puff/puff.c
  ${CMAKE_CURRENT_LIST_DIR}/dump_ui_fixtures.cpp)
target_include_directories(sparxie_ui_fixtures PRIVATE ${SPX_ROOT})
target_link_libraries(sparxie_ui_fixtures PRIVATE Threads::Threads)
if(WIN32)
  target_link_libraries(sparxie_ui_fixtures PRIVATE winhttp windowscodecs ole32 shell32 uuid advapi32)
else()
  sparxie_link_host_platform(sparxie_ui_fixtures)
endif()
