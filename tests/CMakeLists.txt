cmake_minimum_required(VERSION 3.25)
# https://github.com/google/oss-policies-info/blob/main/foundational-cxx-support-matrix.md#foundational-c-support

project(test_sunshine)

include_directories("${CMAKE_SOURCE_DIR}")

enable_testing()

if (WIN32)
    # Standalone MAT sender tests use a mock consumer, never an audio device.
    set(MAT_RECEIVER_TEST_SOURCES
            ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/MatLivePlayback.c
            ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/MatReceiver.c
            ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/MatDepacketizer.c)
    add_executable(mat_live_host_tests mat-live/host_test.cpp ${MAT_RECEIVER_TEST_SOURCES})
    target_link_libraries(mat_live_host_tests PRIVATE OpenSSL::Crypto bcrypt advapi32 shell32 ole32 uuid)
    set_target_properties(mat_live_host_tests PROPERTIES CXX_STANDARD 23 LINK_SEARCH_START_STATIC 1)
    add_test(NAME mat_live_host_tests COMMAND mat_live_host_tests)
    # The test measures real-time deadlines ("Live MAT missed deadline; no burst recovery"), which a runner loaded with three other
    # test processes under `ctest -j` misses now and then. It runs alone; it takes under three seconds.
    set_tests_properties(mat_live_host_tests PROPERTIES TIMEOUT 15 RUN_SERIAL TRUE)
    # Reuse the dependency's authentication/tamper cases without duplicating them.
    add_executable(mat_live_crypto_tests
            ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/tests/MatLiveTest.c
            ${MAT_RECEIVER_TEST_SOURCES})
    target_include_directories(mat_live_crypto_tests PRIVATE ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src)
    target_link_libraries(mat_live_crypto_tests PRIVATE OpenSSL::Crypto)
    add_test(NAME mat_live_crypto_tests COMMAND mat_live_crypto_tests)
    set_tests_properties(mat_live_crypto_tests PROPERTIES TIMEOUT 15)
    add_executable(mat_mock_output_tests mat-live/mock_output_test.c ${MAT_RECEIVER_TEST_SOURCES})
    target_include_directories(mat_mock_output_tests PRIVATE ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src)
    target_link_libraries(mat_mock_output_tests PRIVATE OpenSSL::Crypto)
    add_test(NAME mat_mock_output_tests COMMAND mat_mock_output_tests)
    set_tests_properties(mat_mock_output_tests PROPERTIES TIMEOUT 15)
endif ()

# Add GoogleTest directory to the project
set(GTEST_SOURCE_DIR "${CMAKE_SOURCE_DIR}/third-party/googletest")
set(INSTALL_GTEST OFF)
set(INSTALL_GMOCK OFF)
add_subdirectory("${GTEST_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/googletest")
include_directories("${GTEST_SOURCE_DIR}/googletest/include" "${GTEST_SOURCE_DIR}")

add_executable(endpoint_refresh_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_endpoint_refresh.cpp
        ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/EndpointRefreshProtocol.c)
target_include_directories(endpoint_refresh_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/third-party")
target_link_libraries(endpoint_refresh_unit_tests PRIVATE gtest_main Boost::asio sunshine::tls sunshine_project_options sunshine_coverage)
target_compile_definitions(endpoint_refresh_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
set_target_properties(endpoint_refresh_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_link_libraries(endpoint_refresh_unit_tests PRIVATE ws2_32)
endif ()
add_test(NAME endpoint_refresh_unit_tests COMMAND endpoint_refresh_unit_tests)

# Adapter contract only: DSP fidelity belongs to the SDK, wire validation to common-c.
add_executable(authored_ir_extended_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_authored_ir_extended.cpp
        ${CMAKE_SOURCE_DIR}/src/haptics/authored_ir.cpp
        ${CMAKE_SOURCE_DIR}/src/haptics/authored_ir_extended.cpp
        ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/Ds5HapticsIrStream.c)
target_include_directories(authored_ir_extended_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(authored_ir_extended_unit_tests PRIVATE moonlight::haptics gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(authored_ir_extended_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME authored_ir_extended_unit_tests COMMAND authored_ir_extended_unit_tests)

add_executable(analyze_authored_ir_extended
        ${CMAKE_SOURCE_DIR}/tests/tools/analyze_authored_ir_extended.cpp
        ${CMAKE_SOURCE_DIR}/src/haptics/authored_ir.cpp
        ${CMAKE_SOURCE_DIR}/src/haptics/authored_ir_extended.cpp)
target_include_directories(analyze_authored_ir_extended PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(analyze_authored_ir_extended PRIVATE moonlight::haptics sunshine_project_options)
set_target_properties(analyze_authored_ir_extended PROPERTIES CXX_STANDARD 23)

add_executable(perf_frame_rate_unit_tests
        ${CMAKE_SOURCE_DIR}/src/streaming/perf_recorder.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_perf_frame_rates.cpp)
target_include_directories(perf_frame_rate_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(perf_frame_rate_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
set_target_properties(perf_frame_rate_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    add_executable(ds5_native_usbip_smoke
            ${CMAKE_SOURCE_DIR}/tests/tools/ds5_native_usbip_smoke.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/ds5/ds5_native_client.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/ds5/ds5_pad_audio.cpp
            ${CMAKE_SOURCE_DIR}/src/remote_usb/loopback_usbip_bridge.cpp
            ${CMAKE_SOURCE_DIR}/src/remote_usb/remote_usb_host_controller.cpp
            ${CMAKE_SOURCE_DIR}/src/remote_usb/usbip_stale_port_sweep.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/audio_default_guard.cpp
            ${CMAKE_SOURCE_DIR}/src/ds5/tuning_profile.cpp
            ${CMAKE_SOURCE_DIR}/src/crypto.cpp)
    target_include_directories(ds5_native_usbip_smoke PRIVATE
            "${CMAKE_SOURCE_DIR}"
            "${CMAKE_SOURCE_DIR}/third-party"
            ${FFMPEG_INCLUDE_DIRS}
            "${CMAKE_SOURCE_DIR}/third-party/build-deps/dist/${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}/include")
    target_link_libraries(ds5_native_usbip_smoke PRIVATE
            sunshine_project_options sunshine_crypto Boost::log nlohmann_json::nlohmann_json
            ${Boost_LIBRARIES} ${OPENSSL_LIBRARIES} ${PLATFORM_LIBRARIES}
            alkaidlab_ds5_core alkaidlab_usbip_core setupapi ole32)
    target_compile_options(ds5_native_usbip_smoke PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(ds5_native_usbip_smoke PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
    # Exit code 77 = skipped: the smoke needs the usbip-win2 client (and its driver) installed on the host.
    add_test(NAME ds5_native_usbip_smoke COMMAND ds5_native_usbip_smoke 30000)
    set_tests_properties(ds5_native_usbip_smoke PROPERTIES SKIP_RETURN_CODE 77)
endif ()

if (WIN32)
    # Drives the production virtual microphone session for the verification runs
    # (attach cycles, rate, tone, latency, crash recovery).  Not a unit test.
    add_executable(virtual_mic_harness
            ${CMAKE_SOURCE_DIR}/tests/tools/virtual_mic_harness.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_microphone.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_microphone_selftest.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/usbip_device_transport.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/audio_default_guard.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/capture_endpoint_recorder.cpp
            ${CMAKE_SOURCE_DIR}/src/virtual_usb/uac1_microphone.cpp
            ${CMAKE_SOURCE_DIR}/src/remote_usb/loopback_usbip_bridge.cpp
            ${CMAKE_SOURCE_DIR}/src/remote_usb/remote_usb_host_controller.cpp
            ${CMAKE_SOURCE_DIR}/src/remote_usb/usbip_stale_port_sweep.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp
            ${CMAKE_SOURCE_DIR}/src/crypto.cpp)
    target_include_directories(virtual_mic_harness PRIVATE
            "${CMAKE_SOURCE_DIR}"
            "${CMAKE_SOURCE_DIR}/third-party"
            ${FFMPEG_INCLUDE_DIRS}
            "${CMAKE_SOURCE_DIR}/third-party/build-deps/dist/${CMAKE_SYSTEM_NAME}-${CMAKE_SYSTEM_PROCESSOR}/include")
    target_link_libraries(virtual_mic_harness PRIVATE
            sunshine_project_options sunshine_crypto Boost::log nlohmann_json::nlohmann_json
            ${Boost_LIBRARIES} ${OPENSSL_LIBRARIES} ${PLATFORM_LIBRARIES}
            alkaidlab_usbip_core setupapi cfgmgr32 ole32 avrt winmm)
    target_compile_options(virtual_mic_harness PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(virtual_mic_harness PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
endif ()

if (WIN32)
    set_target_properties(perf_frame_rate_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME perf_frame_rate_unit_tests COMMAND perf_frame_rate_unit_tests)

# The audio endpoint list: shaping and recognition only, no audio API.
add_executable(audio_devices_unit_tests
        ${CMAKE_SOURCE_DIR}/src/audio_devices.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_devices.cpp)
target_include_directories(audio_devices_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(audio_devices_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json sunshine_project_options sunshine_coverage)
set_target_properties(audio_devices_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(audio_devices_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME audio_devices_unit_tests COMMAND audio_devices_unit_tests)

# Which virtual device carries a muted stream, the layout it is asked for and the order of its wave formats: no audio API.
add_executable(audio_sink_plan_unit_tests
        ${CMAKE_SOURCE_DIR}/src/audio_sink_plan.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_sink_plan.cpp)
target_include_directories(audio_sink_plan_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(audio_sink_plan_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(audio_sink_plan_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(audio_sink_plan_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME audio_sink_plan_unit_tests COMMAND audio_sink_plan_unit_tests)

# The wait while the system has no default playback device (one log line per reason and session, the wake-up, the sink read): no audio API.
add_executable(audio_default_wait_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_default_wait.cpp)
target_include_directories(audio_default_wait_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(audio_default_wait_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(audio_default_wait_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(audio_default_wait_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME audio_default_wait_unit_tests COMMAND audio_default_wait_unit_tests)

# Default sink switching at stream start, runtime host_audio toggle, and stream end: no audio API.
add_executable(audio_sink_switch_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_sink_switch.cpp)
target_include_directories(audio_sink_switch_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(audio_sink_switch_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(audio_sink_switch_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(audio_sink_switch_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME audio_sink_switch_unit_tests COMMAND audio_sink_switch_unit_tests)

if (WIN32)
    # Prints what GET /api/audio/devices answers on this machine; reads endpoints only. Not a unit test.
    add_executable(audio_devices_dump
            ${CMAKE_SOURCE_DIR}/tests/tools/audio_devices_dump.cpp
            ${CMAKE_SOURCE_DIR}/src/audio_devices.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/audio_devices.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp)
    target_include_directories(audio_devices_dump PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(audio_devices_dump PRIVATE nlohmann_json::nlohmann_json sunshine_project_options ole32 uuid oleaut32 setupapi cfgmgr32)
    set_target_properties(audio_devices_dump PROPERTIES CXX_STANDARD 23 LINK_SEARCH_START_STATIC 1)
endif ()

add_executable(video_idle_policy_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_video_idle_policy.cpp)
target_include_directories(video_idle_policy_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(video_idle_policy_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(video_idle_policy_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME video_idle_policy_unit_tests COMMAND video_idle_policy_unit_tests)

add_executable(video_pacing_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_video_pacing.cpp)
target_include_directories(video_pacing_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(video_pacing_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(video_pacing_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME video_pacing_unit_tests COMMAND video_pacing_unit_tests)

if (UNIX AND NOT APPLE)
    # The group pacer is a Linux source; it has no Windows counterpart to test there.
    add_executable(frame_pacing_unit_tests
            ${CMAKE_SOURCE_DIR}/src/platform/linux/frame_pacing.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/test_frame_pacing.cpp)
    target_include_directories(frame_pacing_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(frame_pacing_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
    set_target_properties(frame_pacing_unit_tests PROPERTIES CXX_STANDARD 23)
    add_test(NAME frame_pacing_unit_tests COMMAND frame_pacing_unit_tests)

    # HDR EOTF mapping and the microphone state word: both header-only, so the
    # suites link nothing beyond gtest.
    add_executable(hdr_eotf_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_hdr_eotf.cpp)
    target_include_directories(hdr_eotf_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(hdr_eotf_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
    set_target_properties(hdr_eotf_unit_tests PROPERTIES CXX_STANDARD 23)
    add_test(NAME hdr_eotf_unit_tests COMMAND hdr_eotf_unit_tests)

    add_executable(mic_status_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_mic_status.cpp)
    target_include_directories(mic_status_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(mic_status_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
    set_target_properties(mic_status_unit_tests PROPERTIES CXX_STANDARD 23)
    add_test(NAME mic_status_unit_tests COMMAND mic_status_unit_tests)
    # Rows copied out of a portal frame into an image buffer (header-only, no pipewire needed).
    add_executable(portal_frame_copy_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_portal_frame_copy.cpp)
    target_include_directories(portal_frame_copy_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(portal_frame_copy_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
    set_target_properties(portal_frame_copy_unit_tests PROPERTIES CXX_STANDARD 23)
    add_test(NAME portal_frame_copy_unit_tests COMMAND portal_frame_copy_unit_tests)

    # The X11 window picker's title scorer, also Linux-only.
    add_executable(window_title_match_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_window_title_match.cpp)
    target_include_directories(window_title_match_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(window_title_match_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
    set_target_properties(window_title_match_unit_tests PROPERTIES CXX_STANDARD 23)
    add_test(NAME window_title_match_unit_tests COMMAND window_title_match_unit_tests)

    # The lookup against a real X server, headless: only registered where Xvfb and
    # xmessage exist, so a machine without them skips it instead of failing.
    if (X11_FOUND)
        add_executable(x11_lookup_probe
                ${CMAKE_SOURCE_DIR}/tools/x11_lookup_probe.cpp
                ${CMAKE_SOURCE_DIR}/src/platform/linux/x11_window_lookup.cpp
                ${CMAKE_SOURCE_DIR}/src/platform/linux/x11_output_lookup.cpp)
        target_include_directories(x11_lookup_probe PRIVATE "${CMAKE_SOURCE_DIR}/src/platform/linux")
        target_link_libraries(x11_lookup_probe PRIVATE X11::X11 ${CMAKE_DL_LIBS})
        set_target_properties(x11_lookup_probe PROPERTIES CXX_STANDARD 23)

        find_program(XVFB_EXECUTABLE Xvfb)
        find_program(XMESSAGE_EXECUTABLE xmessage)
        if (XVFB_EXECUTABLE AND XMESSAGE_EXECUTABLE)
            add_test(NAME x11_window_lookup_integration
                    COMMAND ${CMAKE_SOURCE_DIR}/tools/test-x11-window-capture.sh $<TARGET_FILE:x11_lookup_probe>)
            set_tests_properties(x11_window_lookup_integration PROPERTIES TIMEOUT 120)
        endif ()
    endif ()

    # The ScreenCast client against a stub portal on a private session bus: headless, and it
    # never touches the user's own bus or shows a picker.
    if (LIBSYSTEMD_FOUND)
        add_executable(portal_stub
                ${CMAKE_SOURCE_DIR}/tests/portal/stub_portal.cpp)
        target_include_directories(portal_stub PRIVATE "${CMAKE_SOURCE_DIR}")
        target_compile_definitions(portal_stub PRIVATE SUNSHINE_HAVE_SDBUS)
        target_link_libraries(portal_stub PRIVATE ${LIBSYSTEMD_LIBRARIES})
        set_target_properties(portal_stub PROPERTIES CXX_STANDARD 23)

        add_executable(portal_client_probe
                ${CMAKE_SOURCE_DIR}/tests/portal/portal_client_probe.cpp
                ${CMAKE_SOURCE_DIR}/src/platform/linux/portal_screencast.cpp)
        target_include_directories(portal_client_probe PRIVATE "${CMAKE_SOURCE_DIR}")
        target_compile_definitions(portal_client_probe PRIVATE SUNSHINE_HAVE_SDBUS)
        target_link_libraries(portal_client_probe PRIVATE ${LIBSYSTEMD_LIBRARIES})
        set_target_properties(portal_client_probe PROPERTIES CXX_STANDARD 23)

        find_program(DBUS_DAEMON_EXECUTABLE dbus-daemon)
        if (DBUS_DAEMON_EXECUTABLE)
            add_test(NAME portal_client_integration
                    COMMAND ${CMAKE_SOURCE_DIR}/tools/test-portal-client.sh
                            $<TARGET_FILE:portal_client_probe>
                            $<TARGET_FILE:portal_stub>)
            set_tests_properties(portal_client_integration PROPERTIES TIMEOUT 60)
        endif ()
    endif ()

    # The PipeWire frame consumer against a private daemon; needs libpipewire at build time and
    # pipewire + wireplumber at run time (a session manager is what links the two streams).
    if (PIPEWIRE_FOUND)
        add_executable(pipewire_capture_probe
                ${CMAKE_SOURCE_DIR}/tests/portal/pipewire_capture_probe.cpp
                ${CMAKE_SOURCE_DIR}/src/platform/linux/portal_capture.cpp)
        target_include_directories(pipewire_capture_probe PRIVATE "${CMAKE_SOURCE_DIR}"
                ${PIPEWIRE_INCLUDE_DIRS})
        target_compile_definitions(pipewire_capture_probe PRIVATE SUNSHINE_HAVE_PIPEWIRE)
        target_link_libraries(pipewire_capture_probe PRIVATE ${PIPEWIRE_LIBRARIES})
        set_target_properties(pipewire_capture_probe PROPERTIES CXX_STANDARD 23)

        find_program(PIPEWIRE_EXECUTABLE pipewire)
        find_program(WIREPLUMBER_EXECUTABLE wireplumber)
        if (PIPEWIRE_EXECUTABLE AND WIREPLUMBER_EXECUTABLE)
            add_test(NAME pipewire_capture_integration
                    COMMAND ${CMAKE_SOURCE_DIR}/tools/test-pipewire-capture.sh
                            $<TARGET_FILE:pipewire_capture_probe>)
            set_tests_properties(pipewire_capture_integration PROPERTIES TIMEOUT 90)
        endif ()
    endif ()

    # The native NVENC encoder, exercised through the production class. It dlopen()s the driver, so
    # a machine without the NVIDIA driver reports "skipping" instead of failing.
    add_executable(nvenc_encoder_probe
            ${CMAKE_SOURCE_DIR}/tools/nvenc_encoder_probe.cpp
            ${CMAKE_SOURCE_DIR}/tests/nvenc/log_severity_stub.cpp
            ${CMAKE_SOURCE_DIR}/src/nvenc/linux/nvenc_cuda.cpp
            ${CMAKE_SOURCE_DIR}/src/nvenc/linux/nvenc_device.cpp
            ${CMAKE_SOURCE_DIR}/src/nvenc/common_impl/nvenc_base.cpp
            ${CMAKE_SOURCE_DIR}/src/nvenc/common_impl/nvenc_utils.cpp
            ${CMAKE_SOURCE_DIR}/src/nvenc/frame_budget.cpp
            ${CMAKE_SOURCE_DIR}/src/stat_trackers.cpp
            ${CMAKE_SOURCE_DIR}/src/video_hdr_bitstream.cpp
            ${CMAKE_SOURCE_DIR}/src/video_dolby_vision.cpp
            ${CMAKE_SOURCE_DIR}/src/video_hdr_metadata.cpp
            ${CMAKE_SOURCE_DIR}/tests/nvenc/config_globals_stub.cpp)
    target_include_directories(nvenc_encoder_probe PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(nvenc_encoder_probe PRIVATE sunshine_project_options sunshine::host_headers sunshine::tls
            Boost::boost Boost::log Boost::filesystem Boost::property_tree Boost::asio Boost::beast Boost::regex
            Boost::format Boost::process ${FFMPEG_LIBRARIES} ${CMAKE_DL_LIBS})
    set_target_properties(nvenc_encoder_probe PROPERTIES CXX_STANDARD 23)
    # BOOST_LOG emits relocations against glibc's severity symbols; the static boost log build the
    # project uses only links as a non-PIE executable.
    target_link_options(nvenc_encoder_probe PRIVATE -no-pie)
    add_test(NAME nvenc_encoder_integration COMMAND nvenc_encoder_probe)
    set_tests_properties(nvenc_encoder_integration PROPERTIES TIMEOUT 120)
    find_program(FFMPEG_EXECUTABLE ffmpeg)
    if (FFMPEG_EXECUTABLE)
      add_test(NAME nvenc_color_integration
              COMMAND ${CMAKE_SOURCE_DIR}/tools/test-nvenc-color.sh $<TARGET_FILE:nvenc_encoder_probe>)
      set_tests_properties(nvenc_color_integration PROPERTIES TIMEOUT 120)
    endif ()
endif ()

add_executable(expected_failures_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_expected_failures.cpp)
target_include_directories(expected_failures_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(expected_failures_unit_tests PRIVATE gtest_main Boost::asio sunshine_project_options sunshine_coverage)
set_target_properties(expected_failures_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME expected_failures_unit_tests COMMAND expected_failures_unit_tests)
add_executable(client_framerate_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_client_framerate.cpp)
target_include_directories(client_framerate_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(client_framerate_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(client_framerate_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME client_framerate_unit_tests COMMAND client_framerate_unit_tests)

add_executable(session_join_stage_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_session_join_stage.cpp)
target_include_directories(session_join_stage_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(session_join_stage_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(session_join_stage_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME session_join_stage_unit_tests COMMAND session_join_stage_unit_tests)

add_executable(broadcast_send_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_broadcast_send.cpp)
target_include_directories(broadcast_send_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(broadcast_send_unit_tests PRIVATE gtest_main Boost::asio sunshine_project_options sunshine_coverage)
set_target_properties(broadcast_send_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_link_libraries(broadcast_send_unit_tests PRIVATE ws2_32)
endif ()
add_test(NAME broadcast_send_unit_tests COMMAND broadcast_send_unit_tests)

add_executable(cover_failure_backoff_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_failure_backoff.cpp)
target_include_directories(cover_failure_backoff_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(cover_failure_backoff_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(cover_failure_backoff_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME cover_failure_backoff_unit_tests COMMAND cover_failure_backoff_unit_tests)

add_executable(cover_download_outcome_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_download_outcome.cpp)
target_include_directories(cover_download_outcome_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(cover_download_outcome_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(cover_download_outcome_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME cover_download_outcome_unit_tests COMMAND cover_download_outcome_unit_tests)

add_executable(encoder_probe_guard_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_encoder_probe_guard.cpp)
target_include_directories(encoder_probe_guard_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(encoder_probe_guard_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(encoder_probe_guard_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME encoder_probe_guard_unit_tests COMMAND encoder_probe_guard_unit_tests)

# The crash handlers and the crash-loop guard in a real process that fails on purpose (tests/tools/gpu_driver_guard_e2e.py): the driver mark, the safe mode.
add_executable(crash_mark_probe
        ${CMAKE_SOURCE_DIR}/src/crash/crash_core.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_common.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_win.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_posix.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_upload.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/log_scrub.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_log.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_env_text.cpp
        ${CMAKE_SOURCE_DIR}/tests/tools/crash_mark_probe.cpp)
target_include_directories(crash_mark_probe PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(crash_mark_probe PRIVATE nlohmann_json::nlohmann_json sunshine::curl Boost::boost
        sunshine_project_options sunshine_coverage Threads::Threads)
if (WIN32)
    target_link_libraries(crash_mark_probe PRIVATE ws2_32)
    set_target_properties(crash_mark_probe PROPERTIES LINK_SEARCH_START_STATIC 1)
else ()
    target_link_options(crash_mark_probe PRIVATE -rdynamic)
endif ()
target_compile_options(crash_mark_probe PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(crash_mark_probe PROPERTIES CXX_STANDARD 23)
find_program(GPU_GUARD_E2E_PYTHON NAMES python3 python)
if (GPU_GUARD_E2E_PYTHON)
    add_test(NAME gpu_driver_guard_e2e
            COMMAND ${GPU_GUARD_E2E_PYTHON} ${CMAKE_SOURCE_DIR}/tests/tools/gpu_driver_guard_e2e.py
            --exe $<TARGET_FILE:crash_mark_probe> --config-dir ${CMAKE_CURRENT_BINARY_DIR}/gpu_driver_guard_e2e)
    set_tests_properties(gpu_driver_guard_e2e PROPERTIES TIMEOUT 300)
endif ()

add_executable(gpu_driver_guard_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_gpu_driver_guard.cpp)
target_include_directories(gpu_driver_guard_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(gpu_driver_guard_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json sunshine_project_options sunshine_coverage Threads::Threads)
set_target_properties(gpu_driver_guard_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME gpu_driver_guard_unit_tests COMMAND gpu_driver_guard_unit_tests)

add_executable(background_probe_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_background_probe.cpp)
target_include_directories(background_probe_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(background_probe_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json sunshine_project_options sunshine_coverage Threads::Threads)
set_target_properties(background_probe_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME background_probe_unit_tests COMMAND background_probe_unit_tests)

add_executable(poster_unit_tests
        ${CMAKE_SOURCE_DIR}/src/nvhttp/poster.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/poster_platform_stubs.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_poster.cpp)
target_include_directories(poster_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_BINARY_DIR}")  # generated version.h
# poster.cpp uses host headers and Boost header-only components. The stub supplies the loggers, appdata directory and
# UTF-8 path conversion used by this standalone target. src/platform/common.h pulls boost/process/v1.hpp through the
# host headers, so that component has to be on the include path on platforms that do not ship it system-wide.
target_link_libraries(poster_unit_tests PRIVATE gtest_main OpenSSL::Crypto Boost::format Boost::log Boost::thread
        Boost::property_tree Boost::process Boost::system
        sunshine::host_headers sunshine_project_options sunshine_coverage)
target_compile_definitions(poster_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
set_target_properties(poster_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME poster_unit_tests COMMAND poster_unit_tests)

add_executable(generated_cover_unit_tests
        ${CMAKE_SOURCE_DIR}/src/generated_cover.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_generated_cover.cpp)
target_include_directories(generated_cover_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(generated_cover_unit_tests PRIVATE gtest_main OpenSSL::Crypto sunshine_project_options sunshine_coverage)
if (WIN32)
    target_link_libraries(generated_cover_unit_tests PRIVATE windowscodecs ole32 shell32 d2d1 dwrite)
endif ()
set_target_properties(generated_cover_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME generated_cover_unit_tests COMMAND generated_cover_unit_tests)

add_executable(generated_cover_render_tool
        ${CMAKE_SOURCE_DIR}/src/generated_cover.cpp
        ${CMAKE_SOURCE_DIR}/tests/tools/generate_cover_renders.cpp)
target_include_directories(generated_cover_render_tool PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(generated_cover_render_tool PRIVATE OpenSSL::Crypto sunshine_project_options)
if (WIN32)
    target_link_libraries(generated_cover_render_tool PRIVATE windowscodecs ole32 shell32 d2d1 dwrite)
endif ()
set_target_properties(generated_cover_render_tool PROPERTIES CXX_STANDARD 23)

add_executable(measured_bitrate_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_measured_bitrate.cpp)
target_include_directories(measured_bitrate_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(measured_bitrate_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(measured_bitrate_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME measured_bitrate_unit_tests COMMAND measured_bitrate_unit_tests)

add_executable(host_bitrate_cap_unit_tests
        ${CMAKE_SOURCE_DIR}/src/streaming/bitrate.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_host_bitrate_cap.cpp)
target_include_directories(host_bitrate_cap_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(host_bitrate_cap_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(host_bitrate_cap_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME host_bitrate_cap_unit_tests COMMAND host_bitrate_cap_unit_tests)

add_executable(dynamic_param_protocol_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_dynamic_param_protocol.cpp ${CMAKE_SOURCE_DIR}/tests/unit/test_display_recovery.cpp)
target_include_directories(dynamic_param_protocol_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(dynamic_param_protocol_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(dynamic_param_protocol_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME dynamic_param_protocol_unit_tests COMMAND dynamic_param_protocol_unit_tests)

add_executable(web_install_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_web_install.cpp)
target_include_directories(web_install_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(web_install_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(web_install_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME web_install_unit_tests COMMAND web_install_unit_tests)

add_executable(pair_link_unit_tests
        ${CMAKE_SOURCE_DIR}/src/confighttp/pair_link.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_pair_link.cpp)
target_include_directories(pair_link_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(pair_link_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage Boost::asio
        $<$<PLATFORM_ID:Windows>:ws2_32>)
set_target_properties(pair_link_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME pair_link_unit_tests COMMAND pair_link_unit_tests)

add_executable(uac1_microphone_unit_tests
        ${CMAKE_SOURCE_DIR}/src/virtual_usb/uac1_microphone.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_uac1_microphone.cpp)
target_include_directories(uac1_microphone_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(uac1_microphone_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(uac1_microphone_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME uac1_microphone_unit_tests COMMAND uac1_microphone_unit_tests)

add_executable(config_overrides_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_config_overrides.cpp)
target_include_directories(config_overrides_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(config_overrides_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(config_overrides_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME config_overrides_unit_tests COMMAND config_overrides_unit_tests)

# The published encoder snapshot and the probe reuse decision: header only, no driver or display.
add_executable(encoder_snapshot_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_encoder_snapshot.cpp)
target_include_directories(encoder_snapshot_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(encoder_snapshot_unit_tests PRIVATE gtest_main Threads::Threads sunshine_project_options sunshine_coverage)
set_target_properties(encoder_snapshot_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(encoder_snapshot_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME encoder_snapshot_unit_tests COMMAND encoder_snapshot_unit_tests)

# Keeping the previous run's log across a restart: std::filesystem only.
add_executable(log_retention_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_log_retention.cpp)
target_include_directories(log_retention_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(log_retention_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(log_retention_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(log_retention_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME log_retention_unit_tests COMMAND log_retention_unit_tests)

# Restoring the host settings to their defaults (the copy, the kept keys, the rotation, the restore, the one-at-a-time gate): std::filesystem only.
add_executable(settings_reset_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_settings_reset.cpp
        ${CMAKE_SOURCE_DIR}/src/settings_reset.cpp)
target_include_directories(settings_reset_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(settings_reset_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(settings_reset_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(settings_reset_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME settings_reset_unit_tests COMMAND settings_reset_unit_tests)

add_executable(default_apps_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_default_apps.cpp)
target_sources(default_apps_unit_tests PRIVATE
        ${CMAKE_SOURCE_DIR}/src/default_apps.cpp
        ${CMAKE_SOURCE_DIR}/src/file_handler.cpp)
if (WIN32)
    # file_handler.cpp converts paths with platf::from_utf8/to_utf8.
    target_sources(default_apps_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp)
endif ()
target_include_directories(default_apps_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(default_apps_unit_tests PRIVATE gtest_main Boost::boost Boost::log Boost::format Boost::property_tree sunshine_project_options sunshine_coverage)
set_target_properties(default_apps_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME default_apps_unit_tests COMMAND default_apps_unit_tests)

add_executable(client_interface_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_client_interface.cpp)
target_include_directories(client_interface_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(client_interface_unit_tests PRIVATE gtest_main Boost::boost Boost::property_tree sunshine_project_options sunshine_coverage)
set_target_properties(client_interface_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME client_interface_unit_tests COMMAND client_interface_unit_tests)

add_executable(display_scale_steps_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_display_scale_steps.cpp)
target_include_directories(display_scale_steps_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(display_scale_steps_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(display_scale_steps_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME display_scale_steps_unit_tests COMMAND display_scale_steps_unit_tests)

add_executable(display_bounded_call_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_display_bounded_call.cpp)
target_include_directories(display_bounded_call_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(display_bounded_call_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(display_bounded_call_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME display_bounded_call_unit_tests COMMAND display_bounded_call_unit_tests)

add_executable(display_settings_restore_unit_tests
        unit/test_display_settings_restore.cpp
        unit/test_privacy_screen_layout.cpp
        ${CMAKE_SOURCE_DIR}/src/display_device/to_string.cpp
        ${CMAKE_SOURCE_DIR}/src/platform/windows/display_device/settings_restore.cpp)
target_link_libraries(display_settings_restore_unit_tests PRIVATE gtest_main Boost::boost Boost::log Boost::format
        nlohmann_json::nlohmann_json sunshine_project_options sunshine_coverage)
set_target_properties(display_settings_restore_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME display_settings_restore_unit_tests COMMAND display_settings_restore_unit_tests)

add_executable(vdd_mode_list_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_vdd_mode_list.cpp)
target_include_directories(vdd_mode_list_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(vdd_mode_list_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        Boost::optional
        sunshine_project_options sunshine_coverage)
set_target_properties(vdd_mode_list_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME vdd_mode_list_unit_tests COMMAND vdd_mode_list_unit_tests)

add_executable(vdd_unreachable_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_vdd_unreachable.cpp)
target_include_directories(vdd_unreachable_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(vdd_unreachable_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(vdd_unreachable_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME vdd_unreachable_unit_tests COMMAND vdd_unreachable_unit_tests)

add_executable(current_capture_target_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_current_capture_target.cpp)
target_include_directories(current_capture_target_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(current_capture_target_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(current_capture_target_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME current_capture_target_unit_tests COMMAND current_capture_target_unit_tests)

add_executable(ds5_tuning_unit_tests
        ${CMAKE_SOURCE_DIR}/src/ds5/tuning_profile.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_tuning.cpp)
target_include_directories(ds5_tuning_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_tuning_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_definitions(ds5_tuning_unit_tests PRIVATE DS5_TUNING_TEST_NATIVE_PATH=1)
set_target_properties(ds5_tuning_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(ds5_tuning_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME ds5_tuning_unit_tests COMMAND ds5_tuning_unit_tests)

add_executable(ds5_attach_policy_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_attach_policy.cpp)
target_include_directories(ds5_attach_policy_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_attach_policy_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_attach_policy_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_attach_policy_unit_tests COMMAND ds5_attach_policy_unit_tests)

include("${CMAKE_CURRENT_LIST_DIR}/ds5_matrix.cmake")

add_executable(ds5_haptics_unit_tests
        ${CMAKE_SOURCE_DIR}/src/haptics/authored_ir.cpp
        ${CMAKE_SOURCE_DIR}/src/haptics/legacy_rumble.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_haptics.cpp)
target_include_directories(ds5_haptics_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_haptics_unit_tests PRIVATE gtest_main moonlight::haptics
        sunshine_project_options sunshine_coverage)
set_target_properties(ds5_haptics_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(ds5_haptics_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME ds5_haptics_unit_tests COMMAND ds5_haptics_unit_tests)

add_executable(ds5_feature_reports_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_feature_reports.cpp)
target_include_directories(ds5_feature_reports_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_feature_reports_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_feature_reports_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_feature_reports_unit_tests COMMAND ds5_feature_reports_unit_tests)

add_executable(ds5_rumble_policy_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_rumble_policy.cpp)
target_include_directories(ds5_rumble_policy_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_rumble_policy_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_rumble_policy_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_rumble_policy_unit_tests COMMAND ds5_rumble_policy_unit_tests)

add_executable(ds5_rumble_test_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_rumble_test.cpp)
target_include_directories(ds5_rumble_test_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_rumble_test_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_rumble_test_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_rumble_test_unit_tests COMMAND ds5_rumble_test_unit_tests)

add_executable(usbip_root_helper_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_usbip_root_helper.cpp)
target_include_directories(usbip_root_helper_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(usbip_root_helper_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(usbip_root_helper_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME usbip_root_helper_unit_tests COMMAND usbip_root_helper_unit_tests)

add_executable(ds5_arrival_policy_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_arrival_policy.cpp)
target_include_directories(ds5_arrival_policy_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_arrival_policy_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_arrival_policy_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_arrival_policy_unit_tests COMMAND ds5_arrival_policy_unit_tests)

add_executable(ds5_report_delta_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_report_delta.cpp)
target_include_directories(ds5_report_delta_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_report_delta_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_report_delta_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_report_delta_unit_tests COMMAND ds5_report_delta_unit_tests)

add_executable(ds5_mic_route_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_mic_route.cpp)
target_include_directories(ds5_mic_route_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_mic_route_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_mic_route_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_mic_route_unit_tests COMMAND ds5_mic_route_unit_tests)

add_executable(ds5_pad_test_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_pad_test.cpp)
target_include_directories(ds5_pad_test_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_pad_test_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_pad_test_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_pad_test_unit_tests COMMAND ds5_pad_test_unit_tests)

add_executable(interrupt_pacing_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_interrupt_pacing.cpp)
target_include_directories(interrupt_pacing_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(interrupt_pacing_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(interrupt_pacing_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME interrupt_pacing_unit_tests COMMAND interrupt_pacing_unit_tests)

if (WIN32)
    add_executable(paced_reply_queue_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_paced_reply_queue.cpp)
    target_include_directories(paced_reply_queue_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(paced_reply_queue_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
    set_target_properties(paced_reply_queue_unit_tests PROPERTIES CXX_STANDARD 23)
    add_test(NAME paced_reply_queue_unit_tests COMMAND paced_reply_queue_unit_tests)
endif ()

add_executable(unicode_input_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_unicode_input.cpp)
target_include_directories(unicode_input_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(unicode_input_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(unicode_input_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME unicode_input_unit_tests COMMAND unicode_input_unit_tests)

add_executable(ds5_haptics_wire_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_haptics_wire.cpp)
target_include_directories(ds5_haptics_wire_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_haptics_wire_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_haptics_wire_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_haptics_wire_unit_tests COMMAND ds5_haptics_wire_unit_tests)

add_executable(ds5_control_extension_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_control_extension.cpp)
target_include_directories(ds5_control_extension_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_control_extension_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
set_target_properties(ds5_control_extension_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_control_extension_unit_tests COMMAND ds5_control_extension_unit_tests)

add_executable(ds5_button_map_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_button_map.cpp)
target_include_directories(ds5_button_map_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ds5_button_map_unit_tests PRIVATE gtest_main alkaidlab_ds5_core sunshine_project_options sunshine_coverage)
set_target_properties(ds5_button_map_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ds5_button_map_unit_tests COMMAND ds5_button_map_unit_tests)

add_executable(pen_barrel_roll_unit_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_pen_barrel_roll.cpp)
target_include_directories(pen_barrel_roll_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}/third-party")
target_link_libraries(pen_barrel_roll_unit_tests PRIVATE gtest_main
        sunshine_project_options sunshine_coverage)
set_target_properties(pen_barrel_roll_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME pen_barrel_roll_unit_tests COMMAND pen_barrel_roll_unit_tests)


# Keep compatibility conversion tests independent of the platform host backends.
add_executable(ai_provider_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_ai_provider.cpp)
target_include_directories(ai_provider_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(ai_provider_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage sunshine_ai_provider)
set_target_properties(ai_provider_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME ai_provider_unit_tests COMMAND ai_provider_unit_tests)

add_executable(beast_http_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/tools/test_beast_http.cpp)
target_include_directories(beast_http_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(beast_http_unit_tests PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES} gtest_main
        sunshine_project_options sunshine_coverage sunshine_crypto)
target_compile_definitions(beast_http_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
set_target_properties(beast_http_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(beast_http_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME beast_http_unit_tests COMMAND beast_http_unit_tests)
set_tests_properties(beast_http_unit_tests PROPERTIES TIMEOUT 60)

add_executable(webhook_transport_tests
        ${CMAKE_SOURCE_DIR}/tests/tools/test_webhook_transport.cpp
        ${CMAKE_SOURCE_DIR}/src/webhook/webhook.cpp
        ${CMAKE_SOURCE_DIR}/src/webhook/webhook_format.cpp)
target_include_directories(webhook_transport_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(webhook_transport_tests PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES} gtest_main
        sunshine_project_options sunshine_coverage sunshine_crypto)
target_compile_definitions(webhook_transport_tests PRIVATE ${SUNSHINE_DEFINITIONS})
set_target_properties(webhook_transport_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(webhook_transport_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME webhook_transport_tests COMMAND webhook_transport_tests)
set_tests_properties(webhook_transport_tests PROPERTIES TIMEOUT 60)

# Exercise real curl transfers and a single-threaded HTTPS listener in isolation.
add_executable(http_safety_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/tools/test_http_safety.cpp
        ${CMAKE_SOURCE_DIR}/src/ai/proxy.cpp)
target_include_directories(http_safety_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(http_safety_unit_tests PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES} gtest_main
        sunshine_project_options sunshine_coverage sunshine_crypto brotli_dec sunshine_ai_provider sunshine_ai_stream)
target_compile_definitions(http_safety_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
set_target_properties(http_safety_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(http_safety_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME http_safety_unit_tests COMMAND http_safety_unit_tests)
set_tests_properties(http_safety_unit_tests PROPERTIES TIMEOUT 45)


if (WIN32)
    # Link fake NVAPI entrypoints from the fixture, never the real driver wrapper.
    add_executable(nvprefs_unit_tests
            ${CMAKE_SOURCE_DIR}/src/platform/windows/nvprefs/driver_settings.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/nvprefs/nvprefs_interface.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/nvprefs/undo_data.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/nvprefs/undo_file.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_nvprefs.cpp)
    target_include_directories(nvprefs_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}" "${CMAKE_SOURCE_DIR}/third-party/nvapi")
    target_link_libraries(nvprefs_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
            sunshine_project_options sunshine_coverage dxgi advapi32)
    target_compile_definitions(nvprefs_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
    set_target_properties(nvprefs_unit_tests PROPERTIES CXX_STANDARD 23 LINK_SEARCH_START_STATIC 1)
    add_test(NAME nvprefs_unit_tests COMMAND nvprefs_unit_tests)
endif ()

# if windows
if (WIN32)
    # For Windows: Prevent overriding the parent project's compiler/linker settings
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)  # cmake-lint: disable=C0103
endif ()

add_executable(hdr_calibration_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_hdr_calibration.cpp
        ${CMAKE_SOURCE_DIR}/src/hdr/calibration.cpp
        ${CMAKE_SOURCE_DIR}/src/hdr/client_display_capabilities.cpp
        ${CMAKE_SOURCE_DIR}/src/display_device/color_profile.cpp
        ${CMAKE_SOURCE_DIR}/src/doctor/doctor.cpp ${CMAKE_SOURCE_DIR}/src/doctor/doctor_text.cpp
        ${CMAKE_SOURCE_DIR}/src/nat_discovery.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/build_info.cpp)
target_include_directories(hdr_calibration_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_BINARY_DIR}")  # generated build_info_defs.h and version.h
target_link_libraries(hdr_calibration_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage alkaidlab_stun_codec)
set_target_properties(hdr_calibration_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(hdr_calibration_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    target_sources(hdr_calibration_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/hdr/session_target.cpp
            ${CMAKE_SOURCE_DIR}/tests/tools/test_hdr_session_target.cpp)
    target_link_libraries(hdr_calibration_unit_tests PRIVATE sunshine::host_headers sunshine::tls
          Boost::log Boost::format Boost::process)
    target_compile_definitions(hdr_calibration_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
endif ()
add_test(NAME hdr_calibration_unit_tests COMMAND hdr_calibration_unit_tests)

# Compiles the real config.cpp update paths. These tests mutate global config
# state and run config::parse, so they cannot join the aggregate suite.
set(CONFIG_RUNTIME_SUPPORT_SOURCES
        ${CMAKE_SOURCE_DIR}/src/config.cpp
        ${CMAKE_SOURCE_DIR}/src/streaming/bitrate.cpp
        ${CMAKE_SOURCE_DIR}/src/file_handler.cpp
        ${CMAKE_SOURCE_DIR}/src/display_device/parsed_config.cpp
        ${CMAKE_SOURCE_DIR}/src/display_device/to_string.cpp
        ${CMAKE_SOURCE_DIR}/src/hdr/calibration.cpp
        ${CMAKE_SOURCE_DIR}/src/hdr/client_display_capabilities.cpp
        ${CMAKE_SOURCE_DIR}/src/display_device/color_profile.cpp
        ${CMAKE_SOURCE_DIR}/src/doctor/doctor.cpp ${CMAKE_SOURCE_DIR}/src/doctor/doctor_text.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/src/nat_discovery.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/build_info.cpp)
add_executable(config_runtime_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/config_runtime_stubs.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_config_runtime.cpp
        ${CONFIG_RUNTIME_SUPPORT_SOURCES})
target_include_directories(config_runtime_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_BINARY_DIR}")  # generated version.h
target_link_libraries(config_runtime_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage
        alkaidlab_stun_codec
        sunshine::host_headers sunshine::tls
        Boost::boost Boost::log Boost::filesystem Boost::property_tree Boost::asio Boost::beast Boost::regex
        Boost::format Boost::process)
set_target_properties(config_runtime_unit_tests PROPERTIES CXX_STANDARD 23)
target_compile_definitions(config_runtime_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
if (WIN32)
    set_target_properties(config_runtime_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    # windows.cmake stages AMF headers here for the host build; config.cpp's
    # encoder-enums branch includes them on Windows.
    target_include_directories(config_runtime_unit_tests SYSTEM PRIVATE "${CMAKE_BINARY_DIR}/amf_include")
    target_link_libraries(config_runtime_unit_tests PRIVATE ws2_32)
endif ()
add_test(NAME config_runtime_unit_tests COMMAND config_runtime_unit_tests)

# AMF rate-control derivation shared by both encoder paths (standalone and
# avcodec-compatible). A regression here is what let the driver's soft-target
# default run unconstrained and blow past the client's bitrate target.
# Windows-only: the AMF headers staged with the AMF/ prefix exist on Windows
# alone, and sunshine::host_headers does not carry them on other platforms.
if (WIN32)
    add_executable(amf_rate_control_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_amf_rate_control.cpp
            ${CMAKE_SOURCE_DIR}/tests/tools/amf_rate_control_test_stubs.cpp
            ${CMAKE_SOURCE_DIR}/src/amf/amf_avcodec_compat.cpp)
    target_include_directories(amf_rate_control_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(amf_rate_control_unit_tests PRIVATE gtest_main Boost::boost Boost::log Boost::format
            sunshine::host_headers sunshine_project_options sunshine_coverage)
    set_target_properties(amf_rate_control_unit_tests PROPERTIES CXX_STANDARD 23)
    target_compile_definitions(amf_rate_control_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
    set_target_properties(amf_rate_control_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    # windows.cmake stages AMF headers here for the host build; the compat
    # adapter and the test both include them.
    target_include_directories(amf_rate_control_unit_tests SYSTEM PRIVATE "${CMAKE_BINARY_DIR}/amf_include")
    add_test(NAME amf_rate_control_unit_tests COMMAND amf_rate_control_unit_tests)
endif ()

# The configuration-upgrade suite runs on its own so the global defaults it
# compares against are the ones a start-up has before any settings file is read.
add_executable(config_upgrade_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/config_runtime_stubs.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_config_upgrade.cpp
        ${CONFIG_RUNTIME_SUPPORT_SOURCES})
target_include_directories(config_upgrade_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_BINARY_DIR}")  # generated version.h
target_link_libraries(config_upgrade_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage
        alkaidlab_stun_codec
        sunshine::host_headers sunshine::tls
        Boost::boost Boost::log Boost::filesystem Boost::property_tree Boost::asio Boost::beast Boost::regex
        Boost::format Boost::process)
set_target_properties(config_upgrade_unit_tests PROPERTIES CXX_STANDARD 23)
target_compile_definitions(config_upgrade_unit_tests PRIVATE
        SUNSHINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        ${SUNSHINE_DEFINITIONS})
if (WIN32)
    set_target_properties(config_upgrade_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    target_include_directories(config_upgrade_unit_tests SYSTEM PRIVATE "${CMAKE_BINARY_DIR}/amf_include")
    target_link_libraries(config_upgrade_unit_tests PRIVATE ws2_32)
endif ()
add_test(NAME config_upgrade_unit_tests COMMAND config_upgrade_unit_tests)

add_executable(gamepad_selection_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_gamepad_selection.cpp)
target_include_directories(gamepad_selection_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(gamepad_selection_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
target_compile_definitions(gamepad_selection_unit_tests PUBLIC ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS})
target_compile_options(gamepad_selection_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(gamepad_selection_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME gamepad_selection_unit_tests COMMAND gamepad_selection_unit_tests)

add_executable(tray_state_unit_tests
        ${CMAKE_SOURCE_DIR}/src/tray/tray_state.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_http_util.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_tray_state.cpp)
target_include_directories(tray_state_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(tray_state_unit_tests
        PRIVATE nlohmann_json::nlohmann_json
        gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(tray_state_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(tray_state_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_sources(tray_state_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/platform/windows/touch_keyboard_session.cpp
            ${CMAKE_SOURCE_DIR}/tests/tools/touch_keyboard_test_stubs.cpp)
    target_link_libraries(tray_state_unit_tests PRIVATE Boost::log Boost::format)
    target_compile_definitions(tray_state_unit_tests PRIVATE ${SUNSHINE_DEFINITIONS})
    set_target_properties(tray_state_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME tray_state_unit_tests COMMAND tray_state_unit_tests)

# 启动画面: the stage vocabulary, the launcher status file and the rules that end the splash are pure.
add_executable(launch_splash_unit_tests
        ${CMAKE_SOURCE_DIR}/src/launch_splash/launch_splash_model.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_splash.cpp)
target_include_directories(launch_splash_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(launch_splash_unit_tests
        PRIVATE nlohmann_json::nlohmann_json
        gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(launch_splash_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(launch_splash_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(launch_splash_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME launch_splash_unit_tests COMMAND launch_splash_unit_tests)

# Session and login-throttle policy are independent of a listening server and
# of the platform display stack, so their suite stays a focused standalone
# target on every host.
add_executable(session_store_unit_tests
        ${CMAKE_SOURCE_DIR}/src/confighttp/session_store.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/login_throttle.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_session_store.cpp)
target_include_directories(session_store_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(session_store_unit_tests PRIVATE gtest_main
        sunshine_project_options sunshine_coverage sunshine_crypto)
target_compile_options(session_store_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(session_store_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(session_store_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME session_store_unit_tests COMMAND session_store_unit_tests)

# Exercise the auth handlers over a real TLS listener without linking the
# platform display and streaming stacks. The test file supplies the small set
# of globals those handlers read.
add_executable(session_auth_routes_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_session_auth_routes.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_asset_https_routes.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/assets.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/auth.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/local_auth_token.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/common.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/session_store.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/login_throttle.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/ui_layout.cpp
        ${CMAKE_SOURCE_DIR}/src/http/server.cpp
        ${CMAKE_SOURCE_DIR}/src/http/client.cpp
        ${CMAKE_SOURCE_DIR}/src/http/types.cpp
        ${CMAKE_SOURCE_DIR}/src/http/tls_trust.cpp)
target_include_directories(session_auth_routes_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(session_auth_routes_unit_tests PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES} gtest_main
        sunshine_project_options sunshine_coverage sunshine_crypto brotli_dec ${PLATFORM_LIBRARIES})
# Both suites use the same test binary; asset files must stay under the test build tree.
set(_asset_route_test_definitions ${SUNSHINE_DEFINITIONS})
list(FILTER _asset_route_test_definitions EXCLUDE REGEX "^SUNSHINE_ASSETS_DIR=")
target_compile_definitions(session_auth_routes_unit_tests PRIVATE ${_asset_route_test_definitions}
        SUNSHINE_ASSETS_DIR="${CMAKE_CURRENT_BINARY_DIR}/asset-route-fixture"
        SUNSHINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(session_auth_routes_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(session_auth_routes_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(session_auth_routes_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME session_auth_routes_unit_tests COMMAND session_auth_routes_unit_tests --gtest_filter=-AssetHttpsRoutes.*)
add_test(NAME asset_https_routes_unit_tests COMMAND session_auth_routes_unit_tests --gtest_filter=AssetHttpsRoutes.*)
set_tests_properties(session_auth_routes_unit_tests asset_https_routes_unit_tests PROPERTIES TIMEOUT 60)

add_executable(sunshinesvc_state_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_sunshinesvc_state.cpp)
target_include_directories(sunshinesvc_state_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(sunshinesvc_state_unit_tests PRIVATE gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(sunshinesvc_state_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(sunshinesvc_state_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(sunshinesvc_state_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME sunshinesvc_state_unit_tests COMMAND sunshinesvc_state_unit_tests)

# The log sink tests exercise Windows file-sharing behavior from the service wrapper.
if (WIN32)
    add_executable(sunshinesvc_log_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_sunshinesvc_log.cpp)
    target_include_directories(sunshinesvc_log_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(sunshinesvc_log_unit_tests PRIVATE gtest_main
            sunshine_project_options sunshine_coverage)
    target_compile_options(sunshinesvc_log_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(sunshinesvc_log_unit_tests PROPERTIES CXX_STANDARD 23)
    set_target_properties(sunshinesvc_log_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    add_test(NAME sunshinesvc_log_unit_tests COMMAND sunshinesvc_log_unit_tests)

    # Started outside the service manager the wrapper installs the crash handler, fails to reach the manager and returns from main. A joinable
    # crash watchdog thread turned that return into std::terminate: exit code 3 and an abort report on every normal stop of the service.
    add_test(NAME sunshinesvc_clean_exit COMMAND sunshinesvc)
    set_tests_properties(sunshinesvc_clean_exit PROPERTIES TIMEOUT 60)
endif ()

add_executable(video_probe_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_video_probe.cpp)
target_include_directories(video_probe_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(video_probe_unit_tests PRIVATE gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(video_probe_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(video_probe_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(video_probe_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME video_probe_unit_tests COMMAND video_probe_unit_tests)

add_executable(frame_contract_unit_tests
        ${CMAKE_SOURCE_DIR}/src/platform/frame_contract.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_frame_contract.cpp)
if (WIN32)
    target_sources(frame_contract_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/platform/windows/frame_contract.cpp)
endif ()
target_include_directories(frame_contract_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(frame_contract_unit_tests PRIVATE gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(frame_contract_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(frame_contract_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(frame_contract_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME frame_contract_unit_tests COMMAND frame_contract_unit_tests)

add_executable(session_info_unit_tests
        ${CMAKE_SOURCE_DIR}/src/session_info.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_session_info.cpp)
target_include_directories(session_info_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(session_info_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_options(session_info_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(session_info_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(session_info_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME session_info_unit_tests COMMAND session_info_unit_tests)

add_executable(network_reachability_unit_tests
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_network_reachability.cpp)
target_include_directories(network_reachability_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(network_reachability_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage ${Boost_LIBRARIES})
target_compile_options(network_reachability_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(network_reachability_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_link_libraries(network_reachability_unit_tests PRIVATE advapi32 authz)
    set_target_properties(network_reachability_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME network_reachability_unit_tests COMMAND network_reachability_unit_tests)

# Telemetry v1: event shapes, scrubbing, consent, queue limits, retry and a fake stream session (no network, no host)
add_executable(telemetry_unit_tests
        ${CMAKE_SOURCE_DIR}/src/telemetry/device_facts.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/events.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/install_journal.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/queue.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/report_slot.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/error_report.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/wer_event.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/self_baseline.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/opt_out.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/service_lifecycle.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/stream_health.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/stream_stats.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/service.cpp
        ${CMAKE_SOURCE_DIR}/src/telemetry/service_log.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_error_report.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_error_code.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_stream_health.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_report_delivery.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_telemetry.cpp)
target_include_directories(telemetry_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(telemetry_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json sunshine_log_templates
        sunshine_project_options sunshine_coverage)
target_compile_options(telemetry_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(telemetry_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(telemetry_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME telemetry_unit_tests COMMAND telemetry_unit_tests)

# 开启串流旅程: when the installer hands the Panel --start-guide (pure rules, no Windows headers)
add_executable(installer_guide_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_installer_guide.cpp)
target_include_directories(installer_guide_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(installer_guide_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
target_compile_options(installer_guide_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(installer_guide_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME installer_guide_tests COMMAND installer_guide_tests)

# Where the program may be installed: the rules for a folder (drive, file system, place, emptiness, length, room) and for the /DIR= switch, with a fake machine (pure rules, no Windows headers)
add_executable(installer_dir_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_installer_dir.cpp)
target_include_directories(installer_dir_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(installer_dir_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
target_compile_options(installer_dir_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(installer_dir_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME installer_dir_tests COMMAND installer_dir_tests)

# WebView2 Runtime step of the install worker: installed / missing and downloaded / download fails, with fakes (pure rules, no Windows headers)
add_executable(installer_webview2_tests ${CMAKE_SOURCE_DIR}/tests/unit/test_installer_webview2.cpp)
target_include_directories(installer_webview2_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(installer_webview2_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage)
target_compile_options(installer_webview2_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(installer_webview2_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME installer_webview2_tests COMMAND installer_webview2_tests)

# Error and fatal log lines carry file:line:function of the statement (src/logging_site.h); header only, Boost.Log
add_executable(logging_site_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_logging_site.cpp)
target_include_directories(logging_site_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(logging_site_unit_tests PRIVATE gtest_main Boost::boost Boost::log sunshine_project_options sunshine_coverage)
set_target_properties(logging_site_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME logging_site_unit_tests COMMAND logging_site_unit_tests)

# 体检: the evaluators, the runner, the JSON and the read-only OS probes
add_executable(doctor_unit_tests
        ${CMAKE_SOURCE_DIR}/src/doctor/doctor.cpp ${CMAKE_SOURCE_DIR}/src/doctor/doctor_text.cpp
        ${CMAKE_SOURCE_DIR}/src/doctor/doctor_os.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_doctor.cpp)
target_include_directories(doctor_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
# with feat/build-identity merged the doctor reads the build identity: its source and the generated build_info_defs.h / version.h
if (EXISTS "${CMAKE_SOURCE_DIR}/src/build_info.cpp")
    target_sources(doctor_unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/build_info.cpp)
    target_include_directories(doctor_unit_tests PRIVATE "${CMAKE_BINARY_DIR}")
endif ()
target_link_libraries(doctor_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage ${Boost_LIBRARIES})
if (WIN32)
    target_link_libraries(doctor_unit_tests PRIVATE ole32 uuid mmdevapi strmiids setupapi advapi32)
    target_compile_definitions(doctor_unit_tests PRIVATE INITGUID)
    set_target_properties(doctor_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
target_compile_options(doctor_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(doctor_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME doctor_unit_tests COMMAND doctor_unit_tests)
add_subdirectory(usbip)
# 版本比较: the date part of a Foundation Sunshine version, against the table shared with the panel and the Web UI
add_executable(version_compare_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_version_compare.cpp)
target_include_directories(version_compare_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_compile_definitions(version_compare_unit_tests PRIVATE
        SUNSHINE_VERSION_VECTORS="${CMAKE_SOURCE_DIR}/tests/fixtures/version_vectors.json")
target_link_libraries(version_compare_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_options(version_compare_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(version_compare_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(version_compare_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME version_compare_unit_tests COMMAND version_compare_unit_tests)

add_executable(system_info_unit_tests
        ${CMAKE_SOURCE_DIR}/src/system_info.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_system_info.cpp)
target_include_directories(system_info_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(system_info_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_options(system_info_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(system_info_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(system_info_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
else ()
    target_sources(system_info_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/system_info_probe.cpp
            ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
            ${CMAKE_SOURCE_DIR}/src/public_address.cpp)
    target_link_libraries(system_info_unit_tests PRIVATE ${Boost_LIBRARIES})
endif ()
add_test(NAME system_info_unit_tests COMMAND system_info_unit_tests)

# Build identity: the compiled record (generated build_info_defs.h and version.h in the build tree) and its JSON contract.
add_executable(build_info_unit_tests
        ${CMAKE_SOURCE_DIR}/src/build_info.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_build_info.cpp)
target_include_directories(build_info_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
target_link_libraries(build_info_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
set_target_properties(build_info_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(build_info_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME build_info_unit_tests COMMAND build_info_unit_tests)
# The binary FILEVERSION encoding: HHMMSS above 65535 is split, every field fits 16 bits.
add_test(NAME rc_version_encoding COMMAND ${CMAKE_COMMAND} -P ${CMAKE_SOURCE_DIR}/tests/cmake/test_rc_version.cmake)
# A git archive tree (no .git) records its commit from cmake/prep/build_identity_archive.txt (export-subst).
add_test(NAME build_info_archive COMMAND ${CMAKE_COMMAND} -P ${CMAKE_SOURCE_DIR}/tests/cmake/test_build_info_archive.cmake WORKING_DIRECTORY ${CMAKE_BINARY_DIR})

# Network check run (net-check-1118): the steps of a run, what each found, and the TCP and UDP results.
add_executable(single_flight_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_single_flight.cpp)
target_include_directories(single_flight_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(single_flight_unit_tests PRIVATE gtest_main sunshine_project_options sunshine_coverage Threads::Threads)
target_compile_options(single_flight_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(single_flight_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(single_flight_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME single_flight_unit_tests COMMAND single_flight_unit_tests)

add_executable(network_check_unit_tests
        ${CMAKE_SOURCE_DIR}/src/network_check.cpp
        ${CMAKE_SOURCE_DIR}/src/nat_discovery.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/src/network_pin.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_network_check.cpp)
target_include_directories(network_check_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(network_check_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json alkaidlab_stun_codec
        sunshine_project_options sunshine_coverage ${Boost_LIBRARIES})
target_compile_options(network_check_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(network_check_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_link_libraries(network_check_unit_tests PRIVATE ws2_32 iphlpapi)
    set_target_properties(network_check_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME network_check_unit_tests COMMAND network_check_unit_tests)

add_executable(network_pin_unit_tests
        ${CMAKE_SOURCE_DIR}/src/network_pin.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_network_pin.cpp)
target_include_directories(network_pin_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(network_pin_unit_tests PRIVATE gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(network_pin_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(network_pin_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_link_libraries(network_pin_unit_tests PRIVATE ws2_32 iphlpapi)
    set_target_properties(network_pin_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME network_pin_unit_tests COMMAND network_pin_unit_tests)

add_executable(network_reachability_sample
        ${CMAKE_SOURCE_DIR}/tests/tools/network_reachability_sample.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability_probe.cpp
        ${CMAKE_SOURCE_DIR}/src/network_pin.cpp)
target_include_directories(network_reachability_sample PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/third-party")
target_link_libraries(network_reachability_sample PRIVATE nlohmann_json::nlohmann_json
        sunshine_project_options Boost::boost ${Boost_LIBRARIES} ${OPENSSL_LIBRARIES}
        ${PLATFORM_LIBRARIES} ${MINIUPNP_LIBRARIES})
target_compile_options(network_reachability_sample PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(network_reachability_sample PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_compile_definitions(network_reachability_sample PRIVATE MINIUPNPC_STATICLIB MINIUPNP_STATICLIB)
    target_link_libraries(network_reachability_sample PRIVATE oleaut32 iphlpapi)
    set_target_properties(network_reachability_sample PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()

add_executable(network_overview_sample
        ${CMAKE_SOURCE_DIR}/tests/tools/network_overview_sample.cpp
        ${CMAKE_SOURCE_DIR}/src/nat_discovery.cpp
        ${CMAKE_SOURCE_DIR}/src/nat_discovery_probe.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability.cpp
        ${CMAKE_SOURCE_DIR}/src/public_address.cpp
        ${CMAKE_SOURCE_DIR}/src/network_reachability_probe.cpp
        ${CMAKE_SOURCE_DIR}/src/network_pin.cpp)
target_include_directories(network_overview_sample PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/third-party")
target_link_libraries(network_overview_sample PRIVATE nlohmann_json::nlohmann_json alkaidlab_stun_codec
        sunshine_project_options Boost::boost ${Boost_LIBRARIES} ${OPENSSL_LIBRARIES}
        ${PLATFORM_LIBRARIES} ${MINIUPNP_LIBRARIES})
target_compile_options(network_overview_sample PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(network_overview_sample PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_compile_definitions(network_overview_sample PRIVATE MINIUPNPC_STATICLIB MINIUPNP_STATICLIB)
    target_link_libraries(network_overview_sample PRIVATE oleaut32 iphlpapi)
    set_target_properties(network_overview_sample PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()

add_executable(system_load_unit_tests
        ${CMAKE_SOURCE_DIR}/src/system_load.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_system_load.cpp)
if (UNIX AND NOT APPLE)
    # The Linux backend is the only one on this platform; the stub covers the rest.
    target_sources(system_load_unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/platform/linux/system_load_linux.cpp)
    target_link_libraries(system_load_unit_tests PRIVATE ${CMAKE_DL_LIBS})
else ()
    target_sources(system_load_unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/src/system_load_stub.cpp)
endif ()
target_include_directories(system_load_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(system_load_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_options(system_load_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(system_load_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    set_target_properties(system_load_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME system_load_unit_tests COMMAND system_load_unit_tests)

add_executable(pyrowave_unit_tests
        ${CMAKE_SOURCE_DIR}/src/pyrowave/types.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/config.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/capabilities.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/gpu_interop.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/packet.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/packetizer.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/session.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/runtime.cpp
        ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/PyrowaveProtocol.c
        ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/PyrowaveReassembly.c
        ${CMAKE_SOURCE_DIR}/tests/tools/pyrowave_test_stubs.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_pyrowave.cpp)
target_include_directories(pyrowave_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
# src/platform/common.h includes boost/process/v1.hpp; the test compiles it through
# the host headers, so the component must be on the include path here too.
target_link_libraries(pyrowave_unit_tests PRIVATE Boost::log Boost::format Boost::process gtest_main
        sunshine_project_options sunshine_coverage)
target_link_libraries(pyrowave_unit_tests PRIVATE sunshine::host_headers)
target_compile_options(pyrowave_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(pyrowave_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_sources(pyrowave_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/pyrowave/dynamic_hdr.cpp
            ${CMAKE_SOURCE_DIR}/src/video_hdr_metadata.cpp
            ${CMAKE_SOURCE_DIR}/src/video_dolby_vision.cpp
            ${CMAKE_SOURCE_DIR}/src/video_hdr_bitstream.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/pyrowave/transport.cpp)
    target_link_libraries(pyrowave_unit_tests PRIVATE Pyrowave::Runtime sunshine::ffmpeg)
    set_target_properties(pyrowave_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME pyrowave_unit_tests COMMAND pyrowave_unit_tests)

add_executable(pyrowave_packetizer_probe
        ${CMAKE_SOURCE_DIR}/src/pyrowave/types.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/packet.cpp
        ${CMAKE_SOURCE_DIR}/src/pyrowave/packetizer.cpp
        ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/PyrowaveProtocol.c
        ${CMAKE_SOURCE_DIR}/tests/tools/pyrowave_test_stubs.cpp
        ${CMAKE_SOURCE_DIR}/tests/tools/pyrowave_packetizer_probe.cpp)
target_include_directories(pyrowave_packetizer_probe PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(pyrowave_packetizer_probe PRIVATE Boost::log Boost::format
        sunshine_project_options sunshine_coverage)
target_compile_options(pyrowave_packetizer_probe PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(pyrowave_packetizer_probe PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)
if (WIN32)
    set_target_properties(pyrowave_packetizer_probe PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME pyrowave_packetizer_probe COMMAND pyrowave_packetizer_probe)

if (WIN32)
    set(HDR_ENCODING_TEST_SOURCE
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_hdr_encoding.cpp)
    add_executable(hdr_encoding_unit_tests
            ${HDR_ENCODING_TEST_SOURCE})
    target_link_libraries(hdr_encoding_unit_tests PRIVATE d3d11 d3dcompiler dxgi gtest_main
            sunshine_project_options sunshine_coverage)
    target_compile_definitions(hdr_encoding_unit_tests PRIVATE
            SUNSHINE_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/windows/assets/shaders/directx")
    set_target_properties(hdr_encoding_unit_tests PROPERTIES CXX_STANDARD 23 LINK_SEARCH_START_STATIC 1)
    add_test(NAME hdr_encoding_unit_tests COMMAND hdr_encoding_unit_tests)

    set(PRE_ENCODE_FILTER_TEST_SOURCE
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_pre_encode_filter.cpp)
    set(TRUEHDR_ADAPTER_LOADER_TEST_SOURCE
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_truehdr_adapter_loader.cpp)

    add_executable(pre_encode_filter_unit_tests
            ${CMAKE_SOURCE_DIR}/src/platform/windows/pre_encode_filter.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/backend_factory.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/rtx_hdr/truehdr_filter.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/rtx_hdr/adapter_loader.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/dlss_nr/dlssnr_filter.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/dlss_nr/hdr_filter.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/dlss_nr/adapter_loader.cpp
            ${CMAKE_SOURCE_DIR}/tests/tools/pre_encode_filter_test_stubs.cpp
            ${PRE_ENCODE_FILTER_TEST_SOURCE})
    target_include_directories(pre_encode_filter_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(pre_encode_filter_unit_tests PRIVATE sunshine::host_headers
            sunshine_project_options sunshine_coverage)
    target_link_libraries(pre_encode_filter_unit_tests
            PRIVATE Boost::log
            Boost::thread
            d3d11
            d3dcompiler
            dxgi
            gtest_main)
    target_compile_definitions(pre_encode_filter_unit_tests PRIVATE
            SUNSHINE_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/windows/assets/shaders/directx")
    target_compile_options(pre_encode_filter_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(pre_encode_filter_unit_tests PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
    add_test(NAME pre_encode_filter_unit_tests COMMAND pre_encode_filter_unit_tests)

    if (SUNSHINE_DLSSNR_AVAILABLE)
        # Hardware/runtime are supplied explicitly; do not add to ordinary CTest.
        get_target_property(_nr_filter_sources pre_encode_filter_unit_tests SOURCES)
        list(REMOVE_ITEM _nr_filter_sources "${PRE_ENCODE_FILTER_TEST_SOURCE}")
        add_executable(dlssnr_pipeline_smoke ${_nr_filter_sources}
                ${CMAKE_SOURCE_DIR}/tests/tools/dlssnr_pipeline_smoke.cpp)
        target_include_directories(dlssnr_pipeline_smoke PRIVATE "${CMAKE_SOURCE_DIR}" "${DLSSNR_TRUST_INCLUDE}")
        target_compile_definitions(dlssnr_pipeline_smoke PRIVATE SUNSHINE_DLSSNR_ADAPTER
                SUNSHINE_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/windows/assets/shaders/directx")
        target_link_libraries(dlssnr_pipeline_smoke PRIVATE Boost::log Boost::thread d3d11 d3dcompiler dxgi bcrypt
                sunshine_project_options sunshine_coverage)
        target_link_libraries(dlssnr_pipeline_smoke PRIVATE sunshine::host_headers)
        set_target_properties(dlssnr_pipeline_smoke PROPERTIES CXX_STANDARD 23 LINK_SEARCH_START_STATIC 1)
        add_dependencies(dlssnr_pipeline_smoke sunshine_dlssnr_adapter)
    endif ()

    add_library(fake_truehdr_adapter SHARED
            ${CMAKE_SOURCE_DIR}/tests/tools/fake_truehdr_adapter.cpp)
    target_link_libraries(fake_truehdr_adapter PRIVATE
            sunshine_project_options sunshine_coverage)
    target_include_directories(fake_truehdr_adapter PRIVATE "${CMAKE_SOURCE_DIR}")
    set_target_properties(fake_truehdr_adapter PROPERTIES
            CXX_STANDARD 23
            PREFIX "")
    add_custom_command(TARGET fake_truehdr_adapter POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E touch "$<TARGET_FILE_DIR:fake_truehdr_adapter>/nvngx_truehdr.dll")

    add_library(fake_truehdr_bad_adapter SHARED
            ${CMAKE_SOURCE_DIR}/tests/tools/fake_truehdr_adapter.cpp)
    target_link_libraries(fake_truehdr_bad_adapter PRIVATE
            sunshine_project_options sunshine_coverage)
    target_include_directories(fake_truehdr_bad_adapter PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(fake_truehdr_bad_adapter PRIVATE FAKE_TRUEHDR_BAD_ABI)
    set_target_properties(fake_truehdr_bad_adapter PROPERTIES
            CXX_STANDARD 23
            PREFIX "")

    add_library(fake_truehdr_failing_adapter SHARED
            ${CMAKE_SOURCE_DIR}/tests/tools/fake_truehdr_adapter.cpp)
    target_link_libraries(fake_truehdr_failing_adapter PRIVATE
            sunshine_project_options sunshine_coverage)
    target_include_directories(fake_truehdr_failing_adapter PRIVATE "${CMAKE_SOURCE_DIR}")
    target_compile_definitions(fake_truehdr_failing_adapter PRIVATE FAKE_TRUEHDR_PROCESS_FAILS)
    set_target_properties(fake_truehdr_failing_adapter PROPERTIES
            CXX_STANDARD 23
            PREFIX "")

    add_executable(truehdr_adapter_loader_unit_tests
            ${CMAKE_SOURCE_DIR}/src/platform/windows/image_enhancement/rtx_hdr/adapter_loader.cpp
            ${TRUEHDR_ADAPTER_LOADER_TEST_SOURCE})
    target_include_directories(truehdr_adapter_loader_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(truehdr_adapter_loader_unit_tests PRIVATE gtest_main
            sunshine_project_options sunshine_coverage)
    target_compile_definitions(truehdr_adapter_loader_unit_tests PRIVATE
            FAKE_TRUEHDR_ADAPTER_PATH="$<TARGET_FILE:fake_truehdr_adapter>"
            FAKE_TRUEHDR_BAD_ADAPTER_PATH="$<TARGET_FILE:fake_truehdr_bad_adapter>"
            FAKE_TRUEHDR_RUNTIME_PATH="$<TARGET_FILE_DIR:fake_truehdr_adapter>/nvngx_truehdr.dll")
    target_compile_options(truehdr_adapter_loader_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(truehdr_adapter_loader_unit_tests PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
    add_dependencies(truehdr_adapter_loader_unit_tests
            fake_truehdr_adapter
            fake_truehdr_bad_adapter)
    add_dependencies(pre_encode_filter_unit_tests
            fake_truehdr_adapter
            fake_truehdr_failing_adapter)
    target_compile_definitions(pre_encode_filter_unit_tests PRIVATE
            FAKE_TRUEHDR_ADAPTER_PATH="$<TARGET_FILE:fake_truehdr_adapter>"
            FAKE_TRUEHDR_FAILING_ADAPTER_PATH="$<TARGET_FILE:fake_truehdr_failing_adapter>"
            FAKE_TRUEHDR_RUNTIME_PATH="$<TARGET_FILE_DIR:fake_truehdr_adapter>/nvngx_truehdr.dll")
    add_test(NAME truehdr_adapter_loader_unit_tests COMMAND truehdr_adapter_loader_unit_tests)

    add_executable(vdd_prerequisite_unit_tests
            ${CMAKE_SOURCE_DIR}/tests/unit/test_vdd_prerequisite.cpp)
    target_include_directories(vdd_prerequisite_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(vdd_prerequisite_unit_tests
            PRIVATE Boost::optional
            gtest_main
            sunshine_project_options sunshine_coverage)
    target_compile_options(vdd_prerequisite_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(vdd_prerequisite_unit_tests PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
    add_test(NAME vdd_prerequisite_unit_tests COMMAND vdd_prerequisite_unit_tests)

    add_executable(credential_store_unit_tests
            ${CMAKE_SOURCE_DIR}/src/ai/credential_store.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/test_credential_store.cpp)
    target_include_directories(credential_store_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(credential_store_unit_tests
            PRIVATE advapi32
            crypt32
            gtest_main
            sunshine_project_options sunshine_coverage)
    target_compile_options(credential_store_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
    set_target_properties(credential_store_unit_tests PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
    add_test(NAME credential_store_unit_tests COMMAND credential_store_unit_tests)
endif ()

if (NOT BUILD_TESTS)
    return()
endif ()

set(REMOTE_USB_SOCKET_LIBRARIES)
if (WIN32)
    list(APPEND REMOTE_USB_SOCKET_LIBRARIES mswsock ws2_32)
endif ()

add_executable(loopback_usbip_bridge_unit_tests
        ${CMAKE_SOURCE_DIR}/src/remote_usb/loopback_usbip_bridge.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_loopback_usbip_bridge.cpp)
target_include_directories(loopback_usbip_bridge_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}")
target_link_libraries(loopback_usbip_bridge_unit_tests
        PRIVATE Boost::asio
        Boost::system
        OpenSSL::Crypto
        ${CMAKE_THREAD_LIBS_INIT}
        ${REMOTE_USB_SOCKET_LIBRARIES}
        gtest_main
        sunshine_project_options sunshine_coverage sunshine_crypto)
target_compile_options(loopback_usbip_bridge_unit_tests PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(loopback_usbip_bridge_unit_tests PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)
add_test(NAME loopback_usbip_bridge_unit_tests COMMAND loopback_usbip_bridge_unit_tests)

add_executable(virtual_touchscreen_unit_tests
        ${CMAKE_SOURCE_DIR}/src/remote_usb/virtual_touchscreen_device.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_virtual_touchscreen_device.cpp)
target_include_directories(virtual_touchscreen_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}")
target_link_libraries(virtual_touchscreen_unit_tests
        PRIVATE Boost::system
        ${CMAKE_THREAD_LIBS_INIT}
        gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(virtual_touchscreen_unit_tests PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(virtual_touchscreen_unit_tests PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)
add_test(NAME virtual_touchscreen_unit_tests COMMAND virtual_touchscreen_unit_tests)

add_executable(remote_usb_process_tree_helper
        ${CMAKE_SOURCE_DIR}/tests/tools/remote_usb_process_tree_helper.cpp)
target_link_libraries(remote_usb_process_tree_helper PRIVATE
        Boost::process Boost::system ${CMAKE_THREAD_LIBS_INIT}
        sunshine_project_options sunshine_coverage)
set_target_properties(remote_usb_process_tree_helper PROPERTIES
        CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)

add_executable(remote_usb_host_controller_unit_tests
        ${CMAKE_SOURCE_DIR}/src/remote_usb/remote_usb_host_controller.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_usb/usbip_stale_port_sweep.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_remote_usb_host_controller.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_usbip_stale_port_sweep.cpp)
if (WIN32)
    target_sources(remote_usb_host_controller_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp)
endif ()
target_include_directories(remote_usb_host_controller_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}")
target_link_libraries(remote_usb_host_controller_unit_tests
        PRIVATE Boost::asio
        Boost::process
        Boost::system
        ${CMAKE_THREAD_LIBS_INIT}
        ${REMOTE_USB_SOCKET_LIBRARIES}
        gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_options(remote_usb_host_controller_unit_tests PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
target_compile_definitions(remote_usb_host_controller_unit_tests PRIVATE
        REMOTE_USB_PROCESS_TREE_HELPER="$<TARGET_FILE:remote_usb_process_tree_helper>")
add_dependencies(remote_usb_host_controller_unit_tests remote_usb_process_tree_helper)
set_target_properties(remote_usb_host_controller_unit_tests PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)
add_test(NAME remote_usb_host_controller_unit_tests COMMAND remote_usb_host_controller_unit_tests)

# Drives the production TLS service for tests/tools/test_reverse_tunnel.py and
# paired Moonlight probe runs, including real usbip-win2 device imports.
add_executable(reverse_tunnel_probe
        ${CMAKE_SOURCE_DIR}/tests/tools/reverse_tunnel_probe.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_usb/reverse_tunnel_service.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_usb/remote_usb_host_controller.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_usb/usbip_stale_port_sweep.cpp)
if (WIN32)
    target_sources(reverse_tunnel_probe PRIVATE
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp)
endif ()
target_include_directories(reverse_tunnel_probe PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(reverse_tunnel_probe PRIVATE
        Boost::asio Boost::process Boost::system Boost::log
        OpenSSL::SSL OpenSSL::Crypto nlohmann_json::nlohmann_json
        ${CMAKE_THREAD_LIBS_INIT} ${REMOTE_USB_SOCKET_LIBRARIES}
        sunshine_project_options sunshine_coverage)
set_target_properties(reverse_tunnel_probe PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)
find_package(Python3 QUIET COMPONENTS Interpreter)
if (Python3_Interpreter_FOUND AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang"
        AND NOT CMAKE_CXX_SIMULATE_ID STREQUAL "MSVC")
    add_test(NAME controller_handoff_probe
            COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/tests/tools/controller_handoff_probe.py"
            --compiler "${CMAKE_CXX_COMPILER}")
    set_tests_properties(controller_handoff_probe PROPERTIES TIMEOUT 60)
endif ()
if(Python3_Interpreter_FOUND)
    add_test(NAME error_code_catalogue_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/telemetry/test_error_code_catalogue.py")
    add_test(NAME cmake_configuration_tests
            COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/tests/tools/test_cmake_configuration.py"
                --source "${CMAKE_SOURCE_DIR}" --cmake "${CMAKE_COMMAND}"
                --compiler "${CMAKE_CXX_COMPILER}")
    set_tests_properties(cmake_configuration_tests PROPERTIES TIMEOUT 180)
endif()
find_program(REVERSE_TUNNEL_OPENSSL_EXECUTABLE openssl)
if (Python3_Interpreter_FOUND AND REVERSE_TUNNEL_OPENSSL_EXECUTABLE)
    # The gate builds the ctest targets only; the probe is built here so the
    # transport test can run from a plain ctest invocation.
    add_test(NAME reverse_tunnel_probe_build
            COMMAND "${CMAKE_COMMAND}" --build "${CMAKE_BINARY_DIR}"
                    --target reverse_tunnel_probe --parallel 4)
    set_tests_properties(reverse_tunnel_probe_build PROPERTIES
            FIXTURES_SETUP REVERSE_TUNNEL_PROBE)
    add_test(NAME reverse_tunnel_transport_tests
            COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_SOURCE_DIR}/tests/tools/test_reverse_tunnel.py"
            "$<TARGET_FILE:reverse_tunnel_probe>"
            --openssl "${REVERSE_TUNNEL_OPENSSL_EXECUTABLE}")
    set_tests_properties(reverse_tunnel_transport_tests PROPERTIES
            TIMEOUT 60
            FIXTURES_REQUIRED REVERSE_TUNNEL_PROBE)
endif ()

# modify SUNSHINE_DEFINITIONS
if (WIN32)
    list(APPEND
            SUNSHINE_DEFINITIONS SUNSHINE_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/windows/assets/shaders/directx")
elseif (NOT APPLE)
    list(APPEND SUNSHINE_DEFINITIONS SUNSHINE_SHADERS_DIR="${CMAKE_SOURCE_DIR}/src_assets/linux/assets/shaders/opengl")
endif ()

set(TEST_DEFINITIONS)  # list will be appended as needed

# this indicates we're building tests in case sunshine needs to adjust some code or add private tests
list(APPEND TEST_DEFINITIONS SUNSHINE_TESTS)

# Exercise enrollment and revocation with a fake core, without opening a tunnel.
set(REMOTE_CONNECT_TEST_SOURCES
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_core_config.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_credential_transaction.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_device_record_store.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_host_key.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_lan_access.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_lan_enrollment.cpp
        ${CMAKE_CURRENT_SOURCE_DIR}/unit/test_remote_connect_service.cpp)
add_executable(remote_connect_unit_tests
        ${REMOTE_CONNECT_TEST_SOURCES}
        ${CMAKE_SOURCE_DIR}/src/remote_connect/core_config.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/credential_transaction.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/device_authorization.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/device_record_store.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/host_key.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/lan_access.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/lan_enrollment.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/protected_file.cpp
        ${CMAKE_SOURCE_DIR}/src/remote_connect/service.cpp)
target_link_libraries(remote_connect_unit_tests PRIVATE
        gtest_main Boost::asio Boost::beast Boost::log Boost::property_tree OpenSSL::Crypto
        enet nlohmann_json::nlohmann_json sunshine_project_options sunshine_coverage)
target_compile_options(remote_connect_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(remote_connect_unit_tests PROPERTIES CXX_STANDARD 23)
if (WIN32)
    target_link_libraries(remote_connect_unit_tests PRIVATE advapi32 iphlpapi ws2_32)
    set_target_properties(remote_connect_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
add_test(NAME remote_connect_unit_tests COMMAND remote_connect_unit_tests)

# Focused pending-pairing suite. It links the pairing registry, the Web UI
# route module and their direct dependencies instead of the full host graph.
add_executable(pairing_pending_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/tests_main.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_pairing_pending.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/pairing_pending_platform_stubs.cpp
        ${CMAKE_SOURCE_DIR}/src/client_family.cpp
        ${CMAKE_SOURCE_DIR}/src/nvhttp/pairing.cpp
        ${CMAKE_SOURCE_DIR}/src/nvhttp/pairing_pending.cpp
        ${CMAKE_SOURCE_DIR}/src/nvhttp/preset_pin.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/pairing.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/auth.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/local_auth_token.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/common.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/login_throttle.cpp
        ${CMAKE_SOURCE_DIR}/src/confighttp/session_store.cpp
        ${CMAKE_SOURCE_DIR}/src/file_handler.cpp
        ${CMAKE_SOURCE_DIR}/src/globals.cpp
        ${CMAKE_SOURCE_DIR}/src/httpcommon.cpp
        ${CMAKE_SOURCE_DIR}/src/logging.cpp
        ${CMAKE_SOURCE_DIR}/src/network.cpp
        ${CMAKE_SOURCE_DIR}/src/tray/tray_state.cpp)
if (WIN32)
    target_sources(pairing_pending_unit_tests PRIVATE
            ${CMAKE_SOURCE_DIR}/src/platform/windows/text_encoding.cpp)
endif ()
target_include_directories(pairing_pending_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_BINARY_DIR}"
        "${CMAKE_SOURCE_DIR}/third-party"
        "${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/enet/include"
        "${CMAKE_SOURCE_DIR}/third-party/nanors"
        "${CMAKE_SOURCE_DIR}/third-party/nanors/deps/obl"
        "${CMAKE_SOURCE_DIR}/third-party/nvenc-headers/1301/include"
        "${FFMPEG_PREPARED_BINARIES}/include")
target_link_libraries(pairing_pending_unit_tests PRIVATE
        sunshine_http sunshine_crypto
        Boost::log Boost::format Boost::filesystem Boost::thread Boost::system
        Boost::property_tree Boost::program_options Boost::process
        Boost::locale Boost::atomic Boost::chrono Boost::date_time
        Boost::container Boost::context Boost::random Boost::charconv
        nlohmann_json::nlohmann_json
        enet
        "${FFMPEG_PREPARED_BINARIES}/lib/libavutil.a"
        gtest_main
        sunshine_project_options sunshine_coverage)
if (WIN32)
    target_link_libraries(pairing_pending_unit_tests PRIVATE
            ${PLATFORM_LIBRARIES} bcrypt iphlpapi)
else ()
    target_link_libraries(pairing_pending_unit_tests PRIVATE m)
endif ()
target_compile_definitions(pairing_pending_unit_tests PRIVATE
        ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS})
target_compile_options(pairing_pending_unit_tests PRIVATE
        $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(pairing_pending_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME pairing_pending_unit_tests COMMAND pairing_pending_unit_tests)
set_tests_properties(pairing_pending_unit_tests PROPERTIES TIMEOUT 120)

file(GLOB_RECURSE TEST_SOURCES CONFIGURE_DEPENDS
        ${CMAKE_SOURCE_DIR}/tests/*.h
        ${CMAKE_SOURCE_DIR}/tests/*.cpp)

# Standalone diagnostic programs under tests/tools have their own targets and
# must not be linked into the aggregate GoogleTest executable.
list(FILTER TEST_SOURCES EXCLUDE REGEX "/tests/tools/")
# The Sparxie host tests have their own target (tests/sparxie/CMakeLists.txt: sparxie_unit_tests, with the fixtures directory it needs); the aggregate executable cannot compile them.
list(FILTER TEST_SOURCES EXCLUDE REGEX "/tests/sparxie/")
# tests/portal and tests/nvenc hold standalone programs and shared stand-ins, not
# GoogleTest cases: they define their own main()/file-scope globals and are linked
# only into the probe targets below.
list(FILTER TEST_SOURCES EXCLUDE REGEX "/tests/portal/")
list(FILTER TEST_SOURCES EXCLUDE REGEX "/tests/nvenc/")
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_hdr_calibration.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_authored_ir_extended.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_devices.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_display_settings_restore.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_privacy_screen_layout.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_sink_plan.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_default_wait.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_audio_sink_switch.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_telemetry.cpp ${CMAKE_SOURCE_DIR}/tests/unit/test_error_code.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_host_bitrate_cap.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_failure_backoff.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_cover_download_outcome.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_encoder_probe_guard.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_gpu_driver_guard.cpp)
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_background_probe.cpp)
# The remote access suite links its own host and runtime stubs.
list(REMOVE_ITEM TEST_SOURCES ${REMOTE_CONNECT_TEST_SOURCES})
# MAT harnesses have independent entrypoints and explicit test targets.
list(FILTER TEST_SOURCES EXCLUDE REGEX "/tests/mat-live/")
# These files already run in registered standalone suites. Keep one copy of
# their assertions and isolate their fixtures from the aggregate host state.
list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/usbip/external_readonly_probe.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_ai_provider.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_build_info.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_version_compare.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_client_family.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_client_fingerprint.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_config_overrides.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_config_runtime.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_config_upgrade.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/config_runtime_stubs.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_current_capture_target.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_default_apps.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_encoder_snapshot.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_log_retention.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_settings_reset.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_launch_splash.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_display_scale_steps.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_endpoint_refresh.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_frame_contract.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_http_util.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_input_activity.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_loopback_usbip_bridge.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_pen_barrel_roll.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_perf_frame_rates.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_pyrowave.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_remote_usb_host_controller.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_usbip_stale_port_sweep.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_rtsp.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_session_auth_routes.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_asset_https_routes.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_session_store.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_sunshinesvc_state.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_tray_state.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_uac1_microphone.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_video_probe.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_virtual_touchscreen_device.cpp
        # This test has a separate Windows-only target.
        ${CMAKE_SOURCE_DIR}/tests/unit/test_amf_rate_control.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/pairing_pending_platform_stubs.cpp
        # These poster tests use private host stubs and must stay in poster_unit_tests.
        ${CMAKE_SOURCE_DIR}/tests/unit/test_poster.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/poster_platform_stubs.cpp)

set(ABR_TEST_STUB_SOURCE ${CMAKE_SOURCE_DIR}/tests/unit/abr_test_stubs.cpp)
list(REMOVE_ITEM TEST_SOURCES ${ABR_TEST_STUB_SOURCE})
if (WIN32)
    # Windows-only suites include fake APIs or backend paths of their own.
    list(REMOVE_ITEM TEST_SOURCES
            ${CMAKE_SOURCE_DIR}/tests/unit/platform/windows/test_nvprefs.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/test_credential_store.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/test_sunshinesvc_log.cpp
            ${CMAKE_SOURCE_DIR}/tests/unit/test_vdd_prerequisite.cpp
            ${HDR_ENCODING_TEST_SOURCE}
            ${PRE_ENCODE_FILTER_TEST_SOURCE}
            ${TRUEHDR_ADAPTER_LOADER_TEST_SOURCE})
    # vdd_edid, foreground_app and mic_queue are Linux-only target files (EDID
    # synthesis for the KMS virtual display, compositor focus producers, the
    # PulseAudio staging queue); their tests have nothing to link on Windows.
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_vdd_edid\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_vdd_instances\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_vdd_primary_plan\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_foreground_app\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_mic_queue\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_display_device_enum\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_edid\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_compositor_output\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_kscreen_modes\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_kscreen_backend\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_niri_ipc\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_mutter_display\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_xrandr_display\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_wlr_randr\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_display_backend\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_kwin_input_device\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_mirror_plan\.cpp")
    list(FILTER TEST_SOURCES EXCLUDE REGEX "test_video_hdr_analyzer\.cpp")
else ()
    # Windows-host test sources must not reach non-Windows builds.
    list(FILTER TEST_SOURCES EXCLUDE REGEX "/tests/unit/platform/windows/")

    # test_ds5_button_map.cpp drives the vendored DS5 core C library and runs in
    # its own ds5_button_map_unit_tests target, whose link line carries that
    # library's include directory. The aggregate suite only links the DS5 core
    # libraries on Windows (see the WIN32 block above), so keep the single copy.
    list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_button_map.cpp)
    # test_ds5_tuning.cpp asserts the native-path key table, which needs
    # DS5_TUNING_TEST_NATIVE_PATH; ds5_tuning_unit_tests defines it. The
    # aggregate host build compiles tuning_profile.cpp without a native DS5
    # path on Linux (tuning_runtime.h returns false there), so its copy would
    # only ever see the analysis keys and fail every store case.
    list(REMOVE_ITEM TEST_SOURCES ${CMAKE_SOURCE_DIR}/tests/unit/test_ds5_tuning.cpp)

    # The Mutter codec test builds sd-bus messages by hand, so it needs the
    # session-bus headers. Without libsystemd the backend under test is the
    # inert half, and there is nothing to assert.
    if (NOT LIBSYSTEMD_FOUND)
        list(FILTER TEST_SOURCES EXCLUDE REGEX "test_mutter_display\\.cpp")
    endif ()
endif ()

if(SUNSHINE_SHARED_HOST_OBJECTS_ENABLED)
    # The host sources are compiled once (sunshine_host_objects); only the files that depend on test-only
    # definitions are compiled again here, with them.
    set(SUNSHINE_SOURCES
            ${SUNSHINE_SEAM_SOURCES}
            $<TARGET_OBJECTS:sunshine_host_objects>
            ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/Ds5HapticsIrStream.c)
else()
    set(SUNSHINE_SOURCES
            ${SUNSHINE_HOST_SOURCES}
            ${PLATFORM_TARGET_FILES}
            ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/Ds5HapticsIrStream.c)
endif()

add_executable(${PROJECT_NAME} ${TEST_SOURCES})
target_sources(${PROJECT_NAME} PRIVATE
        ${SUNSHINE_SOURCES}
        ${CMAKE_SOURCE_DIR}/third-party/moonlight-common-c/src/PyrowaveReassembly.c)
if (WIN32)
    target_link_libraries(${PROJECT_NAME} PRIVATE Pyrowave::Runtime sunshine_windows_resources)
    # ds5_native_client.cpp is part of the host sources and needs the core headers and libraries.
    target_link_libraries(${PROJECT_NAME} PRIVATE alkaidlab_ds5_core alkaidlab_usbip_core)
endif ()
# The network overview in the host sources uses the STUN codec on every platform.
# Asset routes decode the shipped Brotli copy for clients without Accept-Encoding: br.
target_link_libraries(${PROJECT_NAME} PRIVATE alkaidlab_stun_codec brotli_dec sunshine_log_templates)
# The adapter definitions are set per source file in cmake/targets/common.cmake.
if (TARGET sunshine_rtx_video_adapter)
    add_dependencies(${PROJECT_NAME} sunshine_rtx_video_adapter)
endif ()
if (TARGET sunshine_dlssnr_adapter)
    add_dependencies(${PROJECT_NAME} sunshine_dlssnr_adapter)
endif ()

foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(${PROJECT_NAME} ${dep})  # compile these before sunshine
endforeach()

set_target_properties(${PROJECT_NAME} PROPERTIES
        CXX_STANDARD 23
        CXX_STANDARD_REQUIRED ON)
target_link_libraries(${PROJECT_NAME}
        PRIVATE
        ${SUNSHINE_EXTERNAL_LIBRARIES}
        gtest
        ${PLATFORM_LIBRARIES}
        sunshine_project_options sunshine_coverage sunshine_crypto sunshine_ai_provider sunshine_ai_stream)
if (WIN32)
    # src/sparxie/platform.cpp downloads through WinHTTP, as the sunshine target links it;
    # src/generated_cover.cpp draws with Direct2D and DirectWrite and reads icons through the shell.
    target_link_libraries(${PROJECT_NAME} PRIVATE winhttp windowscodecs ole32 shell32 d2d1 dwrite)
endif ()
target_compile_definitions(${PROJECT_NAME} PUBLIC
        SUNSHINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
        ${SUNSHINE_DEFINITIONS}
        ${TEST_DEFINITIONS})
target_compile_options(${PROJECT_NAME} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>;$<$<COMPILE_LANGUAGE:CUDA>:${SUNSHINE_COMPILE_OPTIONS_CUDA};-std=c++17>)  # cmake-lint: disable=C0301
target_link_options(${PROJECT_NAME} PRIVATE)

# Bound hardware and network waits in the aggregate suite.
add_test(NAME ${PROJECT_NAME} COMMAND ${PROJECT_NAME})
set_tests_properties(${PROJECT_NAME} PROPERTIES TIMEOUT 600)

add_executable(abr_unit_tests
        ${CMAKE_SOURCE_DIR}/src/streaming/abr.cpp
        ${CMAKE_SOURCE_DIR}/src/streaming/bitrate.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_abr_reported_loss.cpp
        ${ABR_TEST_STUB_SOURCE})
target_include_directories(abr_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(abr_unit_tests
        PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES}
        gtest_main
        ${PLATFORM_LIBRARIES}
        sunshine_project_options sunshine_coverage)
target_compile_definitions(abr_unit_tests PUBLIC ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS} SUNSHINE_ABR_TESTS)
target_compile_options(abr_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>;$<$<COMPILE_LANGUAGE:CUDA>:${SUNSHINE_COMPILE_OPTIONS_CUDA};-std=c++17>)
target_link_options(abr_unit_tests PRIVATE)
set_target_properties(abr_unit_tests PROPERTIES CXX_STANDARD 23)
foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(abr_unit_tests ${dep})  # compile these before abr_unit_tests
endforeach()
add_test(NAME abr_unit_tests COMMAND abr_unit_tests)

add_executable(app_scan_unit_tests
        ${CMAKE_SOURCE_DIR}/src/app_scan/scanner.cpp
        ${CMAKE_SOURCE_DIR}/src/app_scan/libraries.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/model.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/stream_display.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/region.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/scan.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/storefront.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/vendors.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/hoyo_settings.cpp
        ${CMAKE_SOURCE_DIR}/src/sparxie/zzz_extra.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_app_scan.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_app_scan_libraries.cpp)
target_include_directories(app_scan_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(app_scan_unit_tests
        PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES}
        gtest_main
        ${PLATFORM_LIBRARIES}
        nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_definitions(app_scan_unit_tests PRIVATE SUNSHINE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_compile_options(app_scan_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(app_scan_unit_tests PROPERTIES CXX_STANDARD 23)
foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(app_scan_unit_tests ${dep})
endforeach()
add_test(NAME app_scan_unit_tests COMMAND app_scan_unit_tests)

add_executable(input_activity_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_input_activity.cpp
        ${CMAKE_SOURCE_DIR}/src/input_activity.cpp
        ${CMAKE_SOURCE_DIR}/src/cursor_channel.cpp)
target_include_directories(input_activity_unit_tests PRIVATE
        "${CMAKE_SOURCE_DIR}"
        "${CMAKE_SOURCE_DIR}/third-party")
target_link_libraries(input_activity_unit_tests
        PRIVATE gtest_main
        sunshine_project_options sunshine_coverage)
target_compile_definitions(input_activity_unit_tests PRIVATE INPUT_ACTIVITY_STANDALONE_TEST)
target_compile_options(input_activity_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(input_activity_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME input_activity_unit_tests COMMAND input_activity_unit_tests)

add_executable(launch_session_manager_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_rtsp.cpp
        ${CMAKE_SOURCE_DIR}/src/launch_session_manager.cpp)
target_include_directories(launch_session_manager_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(launch_session_manager_unit_tests
        PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES}
        gtest_main
        ${PLATFORM_LIBRARIES}
        sunshine_project_options sunshine_coverage sunshine_crypto)
target_compile_definitions(launch_session_manager_unit_tests PUBLIC ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS})
target_compile_options(launch_session_manager_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(launch_session_manager_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME launch_session_manager_unit_tests COMMAND launch_session_manager_unit_tests)
foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(launch_session_manager_unit_tests ${dep})
endforeach()

add_executable(client_fingerprint_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_client_fingerprint.cpp
        ${CMAKE_SOURCE_DIR}/src/client_fingerprint.cpp)
target_include_directories(client_fingerprint_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(client_fingerprint_unit_tests
        PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES}
        gtest_main
        ${PLATFORM_LIBRARIES}
        sunshine_project_options sunshine_coverage sunshine_crypto)
target_compile_definitions(client_fingerprint_unit_tests PRIVATE
        ${SUNSHINE_DEFINITIONS}
        CLIENT_FINGERPRINT_STANDALONE_TEST)
target_compile_options(client_fingerprint_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(client_fingerprint_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME client_fingerprint_unit_tests COMMAND client_fingerprint_unit_tests)
foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(client_fingerprint_unit_tests ${dep})
endforeach()

add_executable(client_family_unit_tests
        ${CMAKE_SOURCE_DIR}/tests/unit/test_client_family.cpp
        ${CMAKE_SOURCE_DIR}/src/client_family.cpp)
target_include_directories(client_family_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(client_family_unit_tests
        PRIVATE gtest_main nlohmann_json::nlohmann_json
        sunshine_project_options sunshine_coverage)
target_compile_definitions(client_family_unit_tests PRIVATE
        CLIENT_FAMILY_FIXTURE="${CMAKE_SOURCE_DIR}/tests/fixtures/client_families.json")
target_compile_options(client_family_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(client_family_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME client_family_unit_tests COMMAND client_family_unit_tests)
foreach(dep ${SUNSHINE_TARGET_DEPENDENCIES})
    add_dependencies(client_family_unit_tests ${dep})
endforeach()

if (WIN32)
    # prefer static libraries since we're linking statically
    # this fixes libcurl linking errors when using non MSYS2 version of CMake
    set_target_properties(${PROJECT_NAME} PROPERTIES LINK_SEARCH_START_STATIC 1)
    set_target_properties(abr_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    set_target_properties(client_family_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
    set_target_properties(client_fingerprint_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()

if (WIN32)
    add_executable(vmouse_probe
            ${CMAKE_SOURCE_DIR}/tests/tools/vmouse_probe.cpp
            ${CMAKE_SOURCE_DIR}/tests/tools/vmouse_platform_support.cpp
            ${CMAKE_SOURCE_DIR}/src/platform/windows/virtual_mouse.cpp)
    target_include_directories(vmouse_probe PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(vmouse_probe
            PRIVATE ${SUNSHINE_EXTERNAL_LIBRARIES}
            ${PLATFORM_LIBRARIES}
            sunshine_project_options sunshine_coverage)
    target_compile_definitions(vmouse_probe PUBLIC ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS} SUNSHINE_VIRTUAL_MOUSE_STANDALONE_TEST)
    target_compile_options(vmouse_probe PRIVATE
            $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>
            -fno-profile-arcs
            -fno-test-coverage)
    target_link_options(vmouse_probe PRIVATE
            -fno-profile-arcs
            -fno-test-coverage)
    set_target_properties(vmouse_probe PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)

    add_executable(vmouse_send_diag
            ${CMAKE_SOURCE_DIR}/tests/tools/vmouse_send_diag.cpp)
    target_include_directories(vmouse_send_diag PRIVATE "${CMAKE_SOURCE_DIR}")
    target_link_libraries(vmouse_send_diag
            PRIVATE ${PLATFORM_LIBRARIES}
            sunshine_project_options sunshine_coverage)
    target_compile_definitions(vmouse_send_diag PUBLIC ${SUNSHINE_DEFINITIONS} ${TEST_DEFINITIONS})
    set_target_properties(vmouse_send_diag PROPERTIES
            CXX_STANDARD 23
            LINK_SEARCH_START_STATIC 1)
endif ()

# Crash reports: signature, meta JSON, consent, the pending folder and the upload against a local mock server
add_executable(crash_unit_tests
        ${CMAKE_SOURCE_DIR}/src/crash/crash_core.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_common.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_win.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_posix.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_upload.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/log_scrub.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_log.cpp
        ${CMAKE_SOURCE_DIR}/src/crash/crash_env_text.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_crash.cpp
        ${CMAKE_SOURCE_DIR}/tests/unit/test_log_scrub.cpp)
target_include_directories(crash_unit_tests PRIVATE "${CMAKE_SOURCE_DIR}")
target_link_libraries(crash_unit_tests PRIVATE gtest_main nlohmann_json::nlohmann_json sunshine::curl Boost::boost
        sunshine_project_options sunshine_coverage Threads::Threads)
if (WIN32)
    target_link_libraries(crash_unit_tests PRIVATE ws2_32)
    set_target_properties(crash_unit_tests PROPERTIES LINK_SEARCH_START_STATIC 1)
endif ()
target_compile_options(crash_unit_tests PRIVATE $<$<COMPILE_LANGUAGE:CXX>:${SUNSHINE_COMPILE_OPTIONS}>)
set_target_properties(crash_unit_tests PROPERTIES CXX_STANDARD 23)
add_test(NAME crash_unit_tests COMMAND crash_unit_tests)
set_tests_properties(crash_unit_tests PROPERTIES TIMEOUT 120)
