#!/usr/bin/env bash
# Start a merged 32 MB flash image in esp32sim, once with the board's chips and
# once without any I2C chip, and fail unless both reach "boot complete".
#
#   scripts/sim-boot.sh FLASH_IMAGE OUT_DIR
#
# Linux x86_64. Downloads the simulator and the chip ROM, both pinned by version
# and SHA-256. The simulator runs without --wifi, in an empty network namespace
# (needs root or sudo). OUT_DIR gets a log and a screenshot for each run.
# See docs/SIMULATORS.md.
set -euo pipefail

[ $# -eq 2 ] || { echo "usage: $0 FLASH_IMAGE OUT_DIR" >&2; exit 2; }
IMAGE="$(realpath "$1")"
mkdir -p "$2"
OUT="$(realpath "$2")"
test -f "$IMAGE"

SIM_VERSION=0.5.0
SIM_SHA256=455e2b03bda5f6c7faadc00140fd5000e793d077e708c17e5140743554dbcf14
SIM_NAME="esp32sim-$SIM_VERSION-linux-x86_64"
SIM_URL="https://github.com/mikroverk/esp32sim/releases/download/v$SIM_VERSION/$SIM_NAME.tar.gz"
ROM_VERSION=20260528
ROM_SHA256=caa463d3cbef2430a5a35847c1d9f2f152403b17a802050927ff60c8da54fe46
ROM_URL="https://github.com/espressif/esp-rom-elfs/releases/download/$ROM_VERSION/esp-rom-elfs-$ROM_VERSION.tar.gz"

WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

fetch() {  # url sha256 file
    curl -fsSL --retry 5 --retry-all-errors --retry-delay 5 "$1" -o "$3"
    echo "$2  $3" | sha256sum -c -
}
fetch "$SIM_URL" "$SIM_SHA256" "$WORK/sim.tar.gz"
fetch "$ROM_URL" "$ROM_SHA256" "$WORK/rom.tar.gz"
mkdir "$WORK/sim" "$WORK/rom"
tar -xzf "$WORK/sim.tar.gz" -C "$WORK/sim"
tar -xzf "$WORK/rom.tar.gz" -C "$WORK/rom"
SIM="$WORK/sim/$SIM_NAME/esp32sim"
ROM="$(find "$WORK/rom" -name esp32s3_rev0_rom.elf | head -n 1)"
test -x "$SIM"
test -f "$ROM"

SUDO=()
[ "$(id -u)" -eq 0 ] || SUDO=(sudo)

FAILED=0
fail() { echo "FAIL: $*" >&2; FAILED=1; }

run() {  # name board-arguments...
    local name="$1" status=0
    shift
    echo "=== $name"
    "${SUDO[@]}" unshare --net -- "$SIM" "$@" \
        --rom "$ROM" --flash-mb 32 --psram-mb 8 --boot rom --flash-image "$IMAGE" \
        --no-dump --max-seconds 30 --timeout 300s --exit-on 'boot complete' \
        --tft-png "$OUT/$name.png" 2>&1 | tee "$OUT/$name.log" || status=$?
    [ "$status" -eq 0 ] || fail "$name: simulator exit status $status"
    grep -aq 'boot complete' "$OUT/$name.log" || fail "$name: no 'boot complete'"
    [ -s "$OUT/$name.png" ] || fail "$name: no screenshot"
}

run board --board waveshare-amoled175
# Proves the simulated board has the chip, so its absence below means something.
grep -aq 'AXP2101 online' "$OUT/board.log" || fail "board: the power chip is not online"

# The bare module and the screen: no chip on either I2C bus.
run no-i2c-chips --board custom --device 2:466:466:6:co5300
if grep -aq 'AXP2101 online' "$OUT/no-i2c-chips.log"; then
    fail "no-i2c-chips: reports a power chip that is not there"
fi
grep -aq 'AXP2101 @0x34 not answering' "$OUT/no-i2c-chips.log" ||
    fail "no-i2c-chips: no warning about the missing power chip"

[ "$FAILED" -eq 0 ] && echo "sim boot check passed"
exit "$FAILED"
