#!/usr/bin/env bash
# Run every host test suite. One command, so none can be forgotten.
#
# This exists because one was. jr_display had TWO suites â€” jr_display_hud_tests
# (the procedural renderer) and jr_display_shell_tests (the spatial shell) â€” and
# only the first was being run. Eight failures sat green-looking across several
# commits, hiding a real defect: the nav word's space field was two bits wide,
# so three of the seven ring screens were unreachable.
#
# The lesson is not "remember to run the other one". It is that a suite nobody
# runs is worse than no suite, because it looks like coverage. Add new suites
# HERE, not to a habit.
#
# Host suites, in the order they run:
#   jr_display_hud_tests      components/jr_display/tests   procedural renderer
#   jr_display_shell_tests    components/jr_display/tests   spatial shell
#   jr_display_aquarium_tests components/jr_display/tests   tank motion, pursuit and bites
#   jr_display_frame_tests    components/jr_display/tests   whole-frame hashes: no pixel moved
#   jr_display_expression_tests components/jr_display/tests reaction timing and strip rendering
#   jr_display_canvas_tests   components/jr_display/tests   image ownership across display scans
#   jr_display_companion_tests components/jr_display/tests  portable Rest policy
#   jr_display_glass_tests    components/jr_display/tests   AA type, discs, rings, arcs, glows
#   jr_display_icon_tests     components/jr_display/tests   the icon set: ink, box, clip, alpha
#   jr_display_glass3_ring_tests components/jr_display/tests Glass 3 ring
#   jr_display_glass3_screens_tests components/jr_display/tests Glass 3 screens
#   jr_display_board_tests    components/jr_display/tests   production panel transport
#   jr_display_quiet_vendor_tests components/jr_display/tests pinned playback and frame retry
#   jr_main_shell_tests       main/tests/                   production input routing
#   jr_charge_http_tests      main/tests/                   actual paired charge handler
#   jr_display_http_tests     main/tests/                   actual transfer timing JSON
#   jr_crash_http_tests       main/tests/                   crash JSON and flash map limits
#   jr_aquarium_http_tests    main/tests/                   paired feeding and mirror coordinates
#   jr_security_demo_entry_tests main/tests/                paired demo entry and reboot refusals
#   jr_companion_main_tests   main/tests/                   actual companion orchestration
#   jr_companion_integration_tests main/tests/              orchestration to actual renderer
#   jr_power_sleep_tests      main/tests/                   actual sleep entry coordinator
#   jr_ota_sleep_fence_tests  main/tests/                   actual OTA admission and restoration
#   jr_ui_cue_tests           main/tests/                   production cue wiring, real gate
#   jr_voice_expression_tests main/tests/                   local voice reactions
#   jr_board_gate_tests       main/tests/                   no gateway key, no board poll
#   jr_spoken_jobs_tests      main/tests/                   physical job approval and receipts
#   jr_spoken_transport_tests main/tests/                   board submission retry and errors
#   jr_tools_config_tests     main/tests/                   partial board settings and persistence
#   jr_imu_wom_tests          components/jr_imu/tests       actual command/arming handshake
#   jr_probe_board_json_tests components/jr_probe/tests     the board probe's JSON, real encoder
#   jr_ws_setup_tests         host/                         device setup send and retry budget
#   jr_host_tests             host/                         jr_core + jr_dsp + jr_transport
#   jr_security_room_tests    host/                         passive Bluetooth room counts
#   jr_security_net_tests     host/                         demo DHCP and HTTP metadata
#   jr_tools_template_tests   components/jr_tools/host      the generated JS template
#   test_jarvis_desk          scripts/                      the desk CLI (Python)
#   test_jarvis_doctor        scripts/                      read-only diagnostics
#   test_tools_budget         scripts/                      exec JS generator, probe, tool wording (Python)
#
# A suite must run a positive number of tests to pass; "0 Tests" is a failure,
# and a run in which nothing ran at all exits 2.
#
# No C compiler on PATH (a Windows desk)? With Docker present the C suites
# re-run inside the jarvisnano-hosttests image (gcc:14 + cmake + ninja +
# python3, built from scripts/host-tests.Dockerfile on first use); the Python
# suite runs natively either way. docs/reference/build-toolchain.md has the
# Git Bash path-rewrite finding behind MSYS_NO_PATHCONV=1.
#
#   ./scripts/host-tests.sh          run everything
#   ./scripts/host-tests.sh -q       only report failures and the summary
set -uo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
QUIET=0
[ "${1:-}" = "-q" ] && QUIET=1
# Set by the docker re-exec below: run the C suites only and hand the counts
# back on one plain line instead of printing a verdict.
INNER="${JR_HOST_TESTS_INNER:-0}"
IMAGE="jarvisnano-hosttests"

GREEN='\033[0;32m'; RED='\033[0;31m'; DIM='\033[2m'; NC='\033[0m'
suites_run=0; suites_failed=0; failed_names=""

LOG="$(mktemp)"; INNER_OUT="$(mktemp)"
trap 'rm -f "$LOG" "$INNER_OUT"' EXIT

pass() {  # name summary
    suites_run=$((suites_run + 1))
    [ $QUIET -eq 1 ] || printf "${GREEN}PASS${NC}  %-26s %s\n" "$1" "$2"
}
fail() {  # name reason
    suites_run=$((suites_run + 1)); suites_failed=$((suites_failed + 1))
    failed_names="$failed_names $1"
    printf "${RED}FAIL${NC}  %-26s %s\n" "$1" "$2"
}

have_cc() { command -v cc >/dev/null 2>&1 || command -v gcc >/dev/null 2>&1; }

# python3 first, then python â€” but only one that actually runs (the Windows
# Store ships a `python3` stub that opens a shop window instead).
pick_python() {
    local p
    for p in python3 python; do
        command -v "$p" >/dev/null 2>&1 && "$p" -c 'import sys' >/dev/null 2>&1 && { echo "$p"; return 0; }
    done
    return 1
}

# A CMakeCache written on the other side of the Docker boundary names a source
# dir that does not exist here, and cmake refuses to reuse it. Start that build
# dir over rather than fail on it.
fresh_cache() {  # src bdir
    local cache="$2/CMakeCache.txt" home want
    [ -f "$cache" ] || return 0
    home="$(sed -n 's/^CMAKE_HOME_DIRECTORY:INTERNAL=//p' "$cache")"
    want="$(cygpath -m "$1" 2>/dev/null || echo "$1")"
    [ "$home" = "$1" ] || [ "$home" = "$want" ] && return 0
    printf "${DIM}fresh${NC} %s (its cache was built for %s)\n" "${2#"$ROOT"/}" "$home"
    rm -rf "$2"
}

# Judge a C suite: rc 0 AND a positive count, or it failed. Unity prints
# "N Tests M Failures K Ignored"; the display and tools suites print
# "... passed (N checks)" or "M failure(s) of N checks".
finish_c() {  # name rc out
    local name="$1" rc="$2" out="$3" summary count
    summary="$(printf '%s\n' "$out" \
        | grep -oE '[0-9]+ Tests [0-9]+ Failures [0-9]+ Ignored|[A-Za-z_ ]*passed \([0-9]+ checks\)|[0-9]+ failure\(s\) of [0-9]+ checks' \
        | tail -1 | sed 's/^ *//')"
    count="$(printf '%s' "$summary" | grep -oE '[0-9]+ (Tests|checks)' | tail -1 | cut -d' ' -f1)"
    if [ "$rc" -eq 0 ] && [ "${count:-0}" -gt 0 ] 2>/dev/null; then
        pass "$name" "$summary"
    elif [ "$rc" -eq 0 ]; then
        fail "$name" "exited 0 but ran no tests"
    else
        fail "$name" "${summary:-rc=$rc}"
        printf '%s\n' "$out" | grep -E ':FAIL|^FAIL|Failures|failure' | head -20 | sed 's/^/    /'
    fi
}

# Configure + build one cmake target, then run its binary directly.
run_cmake_suite() {  # src bdir target bin
    local src="$1" bdir="$2" target="$3" bin="$4" out rc
    [ -d "$src" ] || { printf "${DIM}skip${NC} %s (no such directory)\n" "${src#"$ROOT"/}"; return; }
    fresh_cache "$src" "$bdir"
    [ $QUIET -eq 1 ] || printf "${DIM}build${NC} %s\n" "$target"
    if ! (cmake -S "$src" -B "$bdir" >"$LOG" 2>&1 && cmake --build "$bdir" --target "$target" >>"$LOG" 2>&1); then
        fail "$target" "(build)"
        grep -E "error[: ]|CMake Error" "$LOG" | head -5 | sed 's/^/    /'
        return
    fi
    out="$("$bin" 2>&1)"; rc=$?
    finish_c "$target" "$rc" "$out"
}

# Same, but the suite is registered with ctest; -V so the Unity count is
# visible on a pass, not only on failure.
run_ctest_suite() {  # src bdir name
    local src="$1" bdir="$2" name="$3" out rc
    [ -d "$src" ] || { printf "${DIM}skip${NC} %s (no such directory)\n" "${src#"$ROOT"/}"; return; }
    fresh_cache "$src" "$bdir"
    [ $QUIET -eq 1 ] || printf "${DIM}build${NC} %s\n" "$name"
    if ! (cmake -S "$src" -B "$bdir" >"$LOG" 2>&1 && cmake --build "$bdir" >>"$LOG" 2>&1); then
        fail "$name" "(build)"
        grep -E "error[: ]|CMake Error" "$LOG" | head -5 | sed 's/^/    /'
        return
    fi
    out="$(ctest --test-dir "$bdir" --output-on-failure -V 2>&1)"; rc=$?
    finish_c "$name" "$rc" "$out"
}

run_main_shell_suite() {
    local py out rc
    if ! py="$(pick_python)"; then
        fail "jr_main_shell_tests" "no working python3/python on PATH"; return
    fi
    [ $QUIET -eq 1 ] || printf "${DIM}build${NC} jr_main_shell_tests\n"
    out="$("$py" "$ROOT/main/tests/test_shell_input.py" 2>&1)"; rc=$?
    finish_c "jr_main_shell_tests" "$rc" "$out"
}

run_charge_http_suite() {
    local py out rc
    if ! py="$(pick_python)"; then
        fail "jr_charge_http_tests" "no working python3/python on PATH"; return
    fi
    [ $QUIET -eq 1 ] || printf "${DIM}build${NC} jr_charge_http_tests\n"
    out="$("$py" "$ROOT/main/tests/test_charge_http.py" 2>&1)"; rc=$?
    finish_c "jr_charge_http_tests" "$rc" "$out"
}

run_production_python_c_suite() { # suite runner
    local py out rc
    if ! py="$(pick_python)"; then
        fail "$1" "no working python3/python on PATH"; return
    fi
    out="$("$py" "$ROOT/$2" 2>&1)"; rc=$?
    finish_c "$1" "$rc" "$out"
}

run_c_suites() {
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_hud_tests "$ROOT/components/jr_display/tests/build/jr_display_hud_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_shell_tests "$ROOT/components/jr_display/tests/build/jr_display_shell_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_aquarium_tests "$ROOT/components/jr_display/tests/build/jr_display_aquarium_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_frame_tests "$ROOT/components/jr_display/tests/build/jr_display_frame_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_expression_tests "$ROOT/components/jr_display/tests/build/jr_display_expression_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_canvas_tests "$ROOT/components/jr_display/tests/build/jr_display_canvas_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build" \
        jr_display_companion_tests "$ROOT/components/jr_display/tests/build/jr_display_companion_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build"         jr_display_glass_tests "$ROOT/components/jr_display/tests/build/jr_display_glass_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build"         jr_display_icon_tests "$ROOT/components/jr_display/tests/build/jr_display_icon_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build"         jr_display_glass3_ring_tests "$ROOT/components/jr_display/tests/build/jr_display_glass3_ring_tests"
    run_cmake_suite "$ROOT/components/jr_display/tests" "$ROOT/components/jr_display/tests/build"         jr_display_glass3_screens_tests "$ROOT/components/jr_display/tests/build/jr_display_glass3_screens_tests"
    run_production_python_c_suite jr_display_board_tests components/jr_display/tests/test_board.py
    run_production_python_c_suite jr_display_quiet_vendor_tests components/jr_display/tests/test_quiet_vendor.py
    run_main_shell_suite
    run_charge_http_suite
    run_production_python_c_suite jr_display_http_tests main/tests/test_display_http.py
    run_production_python_c_suite jr_crash_http_tests main/tests/test_crash_http.py
    run_production_python_c_suite jr_aquarium_http_tests main/tests/test_aquarium_http.py
    run_production_python_c_suite jr_security_demo_entry_tests main/tests/test_security_demo_entry.py
    run_production_python_c_suite jr_companion_main_tests main/tests/test_companion_main.py
    run_production_python_c_suite jr_companion_integration_tests main/tests/test_companion_integration.py
    run_production_python_c_suite jr_power_sleep_tests main/tests/test_power_sleep.py
    run_production_python_c_suite jr_ota_sleep_fence_tests main/tests/test_ota_sleep_fence.py
    run_production_python_c_suite jr_ui_cue_tests main/tests/test_ui_cue.py
    run_production_python_c_suite jr_voice_expression_tests main/tests/test_voice_expression.py
    run_production_python_c_suite jr_say_privacy_tests main/tests/test_say_privacy.py
    run_production_python_c_suite jr_gfx_stage_tests scripts/test_gfx_stage.py
    run_production_python_c_suite jr_touch_gestures_tests components/jr_hal/tests/test_touch_gestures.py
    run_production_python_c_suite jr_board_gate_tests main/tests/test_board_gate.py
    run_production_python_c_suite jr_spoken_jobs_tests main/tests/test_spoken_jobs.py
    run_production_python_c_suite jr_spoken_transport_tests main/tests/test_spoken_transport.py
    run_production_python_c_suite jr_tools_config_tests main/tests/test_tools_config.py
    run_production_python_c_suite jr_imu_wom_tests components/jr_imu/tests/test_wom.py
    run_production_python_c_suite jr_probe_board_json_tests components/jr_probe/tests/test_board_json.py
    run_production_python_c_suite jr_ws_setup_tests host/test_ws_setup.py
    run_cmake_suite "$ROOT/host" "$ROOT/host/build" jr_host_tests "$ROOT/host/build/jr_host_tests"
    run_cmake_suite "$ROOT/host" "$ROOT/host/build" jr_security_room_tests "$ROOT/host/build/jr_security_room_tests"
    run_cmake_suite "$ROOT/host" "$ROOT/host/build" jr_security_net_tests "$ROOT/host/build/jr_security_net_tests"
    run_ctest_suite "$ROOT/components/jr_tools/host" "$ROOT/build-tools-host" jr_tools_template_tests
}

run_python_suite() {  # name file
    local name="$1" file="$2" py out rc count
    if ! py="$(pick_python)"; then
        fail "$name" "no working python3/python on PATH"; return
    fi
    [ $QUIET -eq 1 ] || printf "${DIM}run${NC}   %s (%s)\n" "$name" "$py"
    out="$(cd "$ROOT" && "$py" -m unittest "$file" 2>&1)"; rc=$?
    count="$(printf '%s\n' "$out" | sed -n 's/^Ran \([0-9][0-9]*\) tests\{0,1\} .*/\1/p' | tail -1)"
    if [ "$rc" -eq 0 ] && [ "${count:-0}" -gt 0 ] 2>/dev/null; then
        pass "$name" "Ran $count tests OK"
    elif [ "$rc" -eq 0 ]; then
        fail "$name" "exited 0 but ran no tests"
    else
        fail "$name" "Ran ${count:-0} tests, rc=$rc"
        printf '%s\n' "$out" | grep -E '^(FAIL|ERROR):' | head -20 | sed 's/^/    /'
    fi
}

ensure_image() {
    docker image inspect "$IMAGE" >/dev/null 2>&1 && return 0
    echo "building $IMAGE (gcc:14 + cmake + ninja + python3) from scripts/host-tests.Dockerfile"
    docker build -q -t "$IMAGE" - <"$ROOT/scripts/host-tests.Dockerfile" >"$LOG" 2>&1 && return 0
    tail -5 "$LOG" | sed 's/^/    /'
    return 1
}

# The C suites in the container. It prints its own per-suite lines; the counts
# come back on one plain "inner:" line and fold into this run's verdict.
run_c_suites_in_docker() {
    local rc line
    if ! ensure_image; then
        fail "c-suites(docker)" "$IMAGE could not be built"; return
    fi
    # Git Bash rewrites "/w" into "C:/Program Files/Git/w" before docker sees
    # it; MSYS_NO_PATHCONV stops that and is inert everywhere else.
    MSYS_NO_PATHCONV=1 docker run --rm -e JR_HOST_TESTS_INNER=1 \
        -v "$ROOT:/w" -w /w "$IMAGE" ./scripts/host-tests.sh "$@" | tee "$INNER_OUT" | grep -v '^inner: '
    rc=${PIPESTATUS[0]}
    line="$(grep -E '^inner: run=[0-9]+ failed=[0-9]+' "$INNER_OUT" | tail -1)"
    if [ -z "$line" ]; then
        fail "c-suites(docker)" "container exited $rc without running the suites"; return
    fi
    suites_run=$((suites_run + $(printf '%s' "$line" | sed 's/.*run=\([0-9]*\).*/\1/')))
    suites_failed=$((suites_failed + $(printf '%s' "$line" | sed 's/.*failed=\([0-9]*\).*/\1/')))
    failed_names="$failed_names$(printf '%s' "$line" | sed 's/.*names=//')"
}

if [ "$INNER" = 1 ]; then
    run_c_suites
    printf 'inner: run=%d failed=%d names=%s\n' "$suites_run" "$suites_failed" "$failed_names"
    [ "$suites_run" -eq 0 ] && exit 2
    [ "$suites_failed" -ne 0 ] && exit 1
    exit 0
fi

if have_cc; then
    run_c_suites
elif command -v docker >/dev/null 2>&1; then
    echo "no cc/gcc on PATH â€” running the C suites in the $IMAGE container"
    run_c_suites_in_docker "$@"
else
    fail "c-suites" "no cc/gcc and no docker on PATH"
fi
run_python_suite test_jarvis_desk scripts/test_jarvis_desk.py
run_python_suite test_jarvis_doctor scripts/test_jarvis_doctor.py
run_python_suite test_jarvisctl_voice scripts/test_jarvisctl_voice.py
run_python_suite test_live_device scripts/test_live_device.py
run_python_suite test_tools_budget scripts/test_tools_budget.py

echo
# Assert what RAN, not just what failed: a suite that never executed reports no
# failures, and "did anything fail?" reads that as success.
printf "suites run: %d   failed: %d\n" "$suites_run" "$suites_failed"
if [ "$suites_run" -eq 0 ]; then
    printf "${RED}NOTHING RAN â€” that is a failure, not a pass${NC}\n"; exit 2
fi
if [ "$suites_failed" -ne 0 ]; then
    printf "${RED}failing:%s${NC}\n" "$failed_names"; exit 1
fi
printf "${GREEN}all %d host suites green${NC}\n" "$suites_run"
