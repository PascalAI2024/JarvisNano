# host/CMakeLists.txt — STANDALONE host test harness (NO ESP-IDF).
#
# This is the load-bearing Phase-0 proof: it compiles the PURE core (jr_core +
# jr_dsp) and the port fakes with a plain host compiler, no ESP-IDF anywhere in
# the include path, and runs a Unity test. If any core file reaches for a
# driver/network/model header, this build fails — which is exactly the
# architectural invariant we want enforced (architecture.md §Enforcement,
# §Testability). Build + run:
#
#     cd host && cmake -B build && cmake --build build && ./build/jr_host_tests
#
cmake_minimum_required(VERSION 3.16)
project(jr_host_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR})

set(REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/..)

# --- The pure core under test. ONLY jr_core + jr_dsp compile here. Note there
#     is deliberately NO path to components/jr_hal, jr_audio, or jr_display, and
#     NO ESP-IDF include dir — the pure core cannot need them.
set(CORE_SRCS
    ${REPO_ROOT}/components/jr_core/src/session.c
    ${REPO_ROOT}/components/jr_core/src/turn_policy.c
    ${REPO_ROOT}/components/jr_core/src/monitors.c
    ${REPO_ROOT}/components/jr_core/src/snapshot.c
    ${REPO_ROOT}/components/jr_core/src/orchestrator.c
    ${REPO_ROOT}/components/jr_core/src/mood.c
    ${REPO_ROOT}/components/jr_core/src/glance.c
    ${REPO_ROOT}/components/jr_core/src/dac_mute.c
    ${REPO_ROOT}/components/jr_core/src/cue.c
    ${REPO_ROOT}/components/jr_core/src/utt_watch.c
    ${REPO_ROOT}/components/jr_core/src/echo_gate.c
    ${REPO_ROOT}/components/jr_core/src/mic_watch.c
    ${REPO_ROOT}/components/jr_core/src/pace.c
    ${REPO_ROOT}/components/jr_core/src/tool_policy.c
    ${REPO_ROOT}/components/jr_core/src/timer.c
    ${REPO_ROOT}/components/jr_core/src/notes.c
    ${REPO_ROOT}/components/jr_core/src/desk_mode.c
    ${REPO_ROOT}/components/jr_core/src/gist.c
    ${REPO_ROOT}/components/jr_core/src/aquarium.c
    ${REPO_ROOT}/components/jr_core/src/voice_history.c
    ${REPO_ROOT}/components/jr_dsp/src/dsp.c
    ${REPO_ROOT}/components/jr_dsp/src/audio_power.c
    ${REPO_ROOT}/components/jr_dsp/src/spectrum.c
)

# --- Run 3: the L2 Gemini transport (builders/framer/parser) compiles here too.
#     It depends ONLY on jr_ports/*, jr_core types, libc, and the vendored cJSON
#     — still NO ESP-IDF (only the device ws-transport adapter, excluded here,
#     references esp_websocket_client). The vendored cJSON is the SAME portable
#     source the device build uses (there via the IDF `json` component).
set(TRANSPORT_SRCS
    ${REPO_ROOT}/components/jr_transport/src/gemini_live.c
    ${REPO_ROOT}/components/jr_transport/vendor/cJSON/cJSON.c
)

# Fixed-register decoding and rolling analytics are portable; the PMIC/I2C adapter is excluded.
set(POWER_DIAGNOSTIC_SRCS
    ${REPO_ROOT}/components/jr_power/src/charge.c
    ${REPO_ROOT}/components/jr_power/src/analytics.c
)

add_executable(jr_host_tests
    ${CMAKE_CURRENT_SOURCE_DIR}/test_core.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_transport.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_soak.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_mood.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_jitter.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_audio_power.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_power_charge.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_power_analytics.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_clock.c
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes/fake_ws_transport.c
    ${CMAKE_CURRENT_SOURCE_DIR}/unity/unity.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_glance.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_cue.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_cue_ui.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_voice_fix.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_voice_history.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_mic_watch.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_pace.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_timer.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_notes.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_desk_mode.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_gist.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_aquarium.c
    ${CMAKE_CURRENT_SOURCE_DIR}/test_spectrum.c
    ${CORE_SRCS}
    ${TRANSPORT_SRCS}
    ${POWER_DIAGNOSTIC_SRCS}
)

target_include_directories(jr_host_tests PRIVATE
    ${REPO_ROOT}/components/jr_core/include
    ${REPO_ROOT}/components/jr_dsp/include
    ${REPO_ROOT}/components/jr_power/include
    ${REPO_ROOT}/components/jr_ports/include
    ${REPO_ROOT}/components/jr_transport/include
    ${REPO_ROOT}/components/jr_transport/vendor/cJSON
    ${CMAKE_CURRENT_SOURCE_DIR}/unity
    ${CMAKE_CURRENT_SOURCE_DIR}/fakes
)

# libm for sqrt() in jr_dsp; Unity needs nothing else.
target_link_libraries(jr_host_tests PRIVATE m)

# -Wall -Wextra keeps the seam honest on the host. The vendored cJSON is a
# third-party single-file lib — keep OUR code clean but do not fail on cJSON's
# own style, so build with warnings on but never as errors.
target_compile_options(jr_host_tests PRIVATE -Wall -Wextra)
target_compile_definitions(jr_host_tests PRIVATE JR_TEST_REPO_ROOT="${REPO_ROOT}")

# Renders the interface cues to WAV files with the firmware's own generator.
# Not part of the test run: cmake --build host/build --target jr_render_cues
add_executable(jr_render_cues EXCLUDE_FROM_ALL
    ${CMAKE_CURRENT_SOURCE_DIR}/render_cues.c
    ${REPO_ROOT}/components/jr_core/src/cue.c)
target_include_directories(jr_render_cues PRIVATE
    ${REPO_ROOT}/components/jr_core/include
    ${REPO_ROOT}/components/jr_ports/include)
target_link_libraries(jr_render_cues PRIVATE m)

enable_testing()
add_test(NAME jr_host_tests COMMAND jr_host_tests)

foreach(demo_suite security_room security_net)
    add_executable(jr_${demo_suite}_tests
        test_${demo_suite}.c
        unity/unity.c
        ${REPO_ROOT}/components/jr_core/src/${demo_suite}.c)
    target_include_directories(jr_${demo_suite}_tests PRIVATE
        unity ${REPO_ROOT}/components/jr_core/include)
    target_compile_options(jr_${demo_suite}_tests PRIVATE -Wall -Wextra)
    add_test(NAME jr_${demo_suite}_tests COMMAND jr_${demo_suite}_tests)
endforeach()

# Display suite rides the same ctest run as its own binary — no include paths
# leak between the trees (the jr_display tests drifted silently behind an API
# change on 2026-08-27 precisely because they lived outside this run).
add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../components/jr_display/tests
                 ${CMAKE_BINARY_DIR}/jr_display_tests)
