# Small reusable modules; variant-bearing host/backend sources stay on their owners.
add_library(sunshine_crypto STATIC "${PROJECT_SOURCE_DIR}/src/crypto.cpp")
target_link_libraries(sunshine_crypto PUBLIC sunshine::tls)

add_library(sunshine_ai_provider STATIC "${PROJECT_SOURCE_DIR}/src/ai/provider.cpp")
target_link_libraries(sunshine_ai_provider PUBLIC nlohmann_json::nlohmann_json)

add_library(sunshine_ai_stream STATIC "${PROJECT_SOURCE_DIR}/src/ai/http_stream.cpp")
target_link_libraries(sunshine_ai_stream PUBLIC sunshine_http Threads::Threads)

add_library(alkaidlab_dns STATIC
        "${PROJECT_SOURCE_DIR}/src/dns_txt/dns_txt.cpp"
        "${PROJECT_SOURCE_DIR}/src/dns_txt/providers.cpp")
add_library(alkaidlab::dns ALIAS alkaidlab_dns)
target_link_libraries(alkaidlab_dns PUBLIC sunshine_http)

foreach(_module IN ITEMS crypto ai_provider ai_stream)
    target_link_libraries("sunshine_${_module}" PRIVATE sunshine_project_options sunshine_coverage)
    target_include_directories("sunshine_${_module}" PUBLIC "${PROJECT_SOURCE_DIR}")
    target_compile_features("sunshine_${_module}" PUBLIC cxx_std_23)
    target_compile_options("sunshine_${_module}" PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
endforeach()

target_link_libraries(alkaidlab_dns PRIVATE sunshine_project_options sunshine_coverage)
target_include_directories(alkaidlab_dns PUBLIC "${PROJECT_SOURCE_DIR}")
target_compile_features(alkaidlab_dns PUBLIC cxx_std_23)
target_compile_options(alkaidlab_dns PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)

add_library(alkaidlab_crypto_manifest STATIC
        "${PROJECT_SOURCE_DIR}/src/crypto/manifest/manifest.cpp"
        "${PROJECT_SOURCE_DIR}/src/crypto/manifest/manifest.h")
add_library(alkaidlab::crypto::manifest ALIAS alkaidlab_crypto_manifest)
target_link_libraries(alkaidlab_crypto_manifest PUBLIC OpenSSL::Crypto)

target_link_libraries(alkaidlab_crypto_manifest PRIVATE sunshine_project_options sunshine_coverage)
target_include_directories(alkaidlab_crypto_manifest PUBLIC "${PROJECT_SOURCE_DIR}")
target_compile_features(alkaidlab_crypto_manifest PUBLIC cxx_std_23)
target_compile_options(alkaidlab_crypto_manifest PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)

list(APPEND SUNSHINE_EXTERNAL_LIBRARIES alkaidlab::dns alkaidlab::crypto::manifest)

# Use the system IDNA implementation without requiring ICU DLLs on Windows.
if(WIN32)
    set(SUNSHINE_IDNA_LIBRARY normaliz)
else()
    find_package(ICU QUIET COMPONENTS uc)
    if(NOT ICU_FOUND AND APPLE)
        # Homebrew's icu4c is keg-only, so a fresh macOS build that follows the
        # documentation does not have it on the default search path.
        execute_process(COMMAND brew --prefix icu4c
            OUTPUT_VARIABLE sunshine_brew_icu
            RESULT_VARIABLE sunshine_brew_icu_result
            OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
        if(sunshine_brew_icu_result EQUAL 0 AND EXISTS "${sunshine_brew_icu}")
            set(ICU_ROOT "${sunshine_brew_icu}" CACHE PATH "ICU root directory")
        endif()
    endif()
    find_package(ICU REQUIRED COMPONENTS uc)
    set(SUNSHINE_IDNA_LIBRARY ICU::uc)
endif()
list(APPEND SUNSHINE_EXTERNAL_LIBRARIES ${SUNSHINE_IDNA_LIBRARY})

if(WIN32)
    # RC needs no application/Boost include graph. A separate object target
    # also prevents windres preprocessing from exceeding cmd.exe's size limit.
    add_library(sunshine_windows_resources OBJECT "${PROJECT_BINARY_DIR}/windows.rc")
    target_link_libraries(sunshine_windows_resources PRIVATE sunshine_project_options)
endif()
