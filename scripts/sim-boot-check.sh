#!/usr/bin/env bash
# Start the built release image in esp32sim (docs/SIMULATORS.md), twice:
#   board          the 1.75C board model: boot must finish and find the power chip
#   chips-missing  a bare panel: boot must finish and say the power chip is missing
# Run after ./scripts/build-v5.sh. Logs and screenshots land in build/sim/.
# Needs Linux x86_64, Docker, curl and sha256sum.
#
# Environment (optional):
#   SIM_OUT_DIR      output directory (default build/sim)
#   SIM_TOOLS_DIR    download cache (default .build_tools/sim)
#   SIM_MAX_SECONDS  emulated-time limit per run (default 30)
#   SIM_TIMEOUT      wall-clock limit per run, in seconds (default 180)
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD="$ROOT/build"
OUT="${SIM_OUT_DIR:-$BUILD/sim}"
TOOLS="${SIM_TOOLS_DIR:-$ROOT/.build_tools/sim}"
IMAGE="${IDF_DOCKER_IMAGE:-espressif/idf:v5.5.6}"
MAX_SECONDS="${SIM_MAX_SECONDS:-30}"
WALL="${SIM_TIMEOUT:-180}"

SIM_VERSION=0.5.0
SIM_NAME="esp32sim-$SIM_VERSION-linux-x86_64"
SIM_URL="https://github.com/mikroverk/esp32sim/releases/download/v$SIM_VERSION/$SIM_NAME.tar.gz"
# Upstream publishes no checksum for this file; this is the digest of the download we tested.
SIM_SHA=455e2b03bda5f6c7faadc00140fd5000e793d077e708c17e5140743554dbcf14

# Espressif's mask ROMs: the release `esp32sim-mcp setup` fetches. The tarball digest
# matches upstream's esp-rom-elfs-20260528-checksum.sha256 and ESP-IDF 5.5.6 tools.json.
ROM_RELEASE=20260528
ROM_URL="https://github.com/espressif/esp-rom-elfs/releases/download/$ROM_RELEASE/esp-rom-elfs-$ROM_RELEASE.tar.gz"
ROM_SHA=caa463d3cbef2430a5a35847c1d9f2f152403b17a802050927ff60c8da54fe46
ROM_ELF=esp32s3_rev0_rom.elf
ROM_ELF_SHA=c0ce0f338d1de1bdc6efbef1591779a2a42c1ab7d759d3c6ae8ae63a7dd34cfd

log() { printf '[sim-boot] %s\n' "$*"; }
die() { printf '[sim-boot] FAIL: %s\n' "$*" >&2; exit 1; }

verify() { # FILE SHA256
    echo "$2  $1" | sha256sum --check --status ||
        die "SHA-256 mismatch for $1 (expected $2, got $(sha256sum "$1" | cut -d' ' -f1))"
}

fetch() { # URL SHA256 FILE -- a cached file is verified again on every run
    if [ ! -f "$3" ]; then
        log "downloading $1"
        mkdir -p "$(dirname "$3")"
        curl -fsSL --retry 3 --max-time 300 -o "$3.part" "$1" || die "download failed: $1"
        mv "$3.part" "$3"
    fi
    verify "$3" "$2"
}

[ -f "$BUILD/flash_args" ] || die "no $BUILD/flash_args; run ./scripts/build-v5.sh first"

# The build container runs as root, so on Linux build/ may not be ours to write to.
if ! mkdir -p "$OUT" 2>/dev/null || [ ! -w "$OUT" ]; then
    [ "$OUT" = "$BUILD/sim" ] || die "cannot write to $OUT"
    docker run --rm --network none -v "$BUILD:/build" --entrypoint sh "$IMAGE" \
        -c "mkdir -p /build/sim && chown $(id -u):$(id -g) /build/sim"
fi
OUT="$(cd "$OUT" && pwd)"
# A leftover log or screenshot must never satisfy a check.
rm -f "$OUT"/{board,chips-missing}.{log,png}

fetch "$SIM_URL" "$SIM_SHA" "$TOOLS/sim-download/$SIM_NAME.tar.gz"
fetch "$ROM_URL" "$ROM_SHA" "$TOOLS/rom-download/esp-rom-elfs-$ROM_RELEASE.tar.gz"

WORK="$(mktemp -d)"
CONTAINER="sim-boot-$$"
trap 'docker rm -f "$CONTAINER" >/dev/null 2>&1 || true; rm -rf "$WORK"' EXIT
mkdir "$WORK/sim" "$WORK/rom" "$WORK/flash"
tar -xzf "$TOOLS/sim-download/$SIM_NAME.tar.gz" -C "$WORK/sim" "$SIM_NAME/esp32sim"
tar -xzf "$TOOLS/rom-download/esp-rom-elfs-$ROM_RELEASE.tar.gz" -C "$WORK/rom" "$ROM_ELF"
verify "$WORK/rom/$ROM_ELF" "$ROM_ELF_SHA"

log "merging the flash image"
docker run --rm --network none --user "$(id -u):$(id -g)" \
    -v "$BUILD:/build:ro" -v "$WORK/flash:/out" -w /build "$IMAGE" \
    bash -c 'python -m esptool --chip esp32s3 merge_bin --fill-flash-size 32MB -o /out/full32.bin @flash_args' \
    >"$WORK/merge.log" 2>&1 || { cat "$WORK/merge.log" >&2; die "esptool merge_bin failed"; }

FAILURES=()
fail() { FAILURES+=("$NAME: $1"); }

has() { grep -qaF -- "$1" "$OUT/$NAME.log"; }

simulate() { # NAME BOARD_ARGS...
    NAME="$1"
    shift
    local rc=0 start=$SECONDS
    log "run '$NAME'"
    # --network none, and never --wifi/--hostfwd: the firmware under test has no way out.
    # No -e beyond the ROM path, so nothing from the CI environment gets in.
    # The outer timeout catches a simulator that ignores its own --timeout.
    timeout -k 10 "$((WALL + 30))" docker run --rm --init --name "$CONTAINER" \
        --network none --read-only --cap-drop ALL --security-opt no-new-privileges \
        --user "$(id -u):$(id -g)" \
        -v "$WORK/sim/$SIM_NAME:/sim:ro" -v "$WORK/rom:/rom:ro" -v "$WORK/flash:/flash:ro" \
        -v "$OUT:/out" -e ESP32SIM_ROM_DIR=/rom --entrypoint /sim/esp32sim "$IMAGE" \
        "$@" --flash-mb 32 --psram-mb 8 --boot rom --flash-image /flash/full32.bin \
        --no-dump --max-seconds "$MAX_SECONDS" --timeout "$WALL" \
        --exit-on 'boot complete' --tft-png "/out/$NAME.png" \
        >"$OUT/$NAME.log" 2>&1 || rc=$?
    docker rm -f "$CONTAINER" >/dev/null 2>&1 || true
    # CI publishes the log, and the repository keeps MAC addresses out of public files.
    sed -i -E -e 's/([0-9a-fA-F]{2}:){5}[0-9a-fA-F]{2}/xx:xx:xx:xx:xx:xx/g' \
        -e 's/(JarvisNano-)[0-9A-F]{6}/\1XXXXXX/g' "$OUT/$NAME.log"
    log "run '$NAME': exit $rc after $((SECONDS - start)) s"
    case $rc in
        0) ;;
        124 | 137) fail "timed out (wall-clock limit, SIM_TIMEOUT=$WALL s)" ;;
        *) fail "simulator exit status $rc" ;;
    esac
    has 'boot complete' || fail "log has no 'boot complete'"
    [ -s "$OUT/$NAME.png" ] || fail "no screenshot"
}

simulate board --board waveshare-amoled175
# Positive control: proves the line that must be absent below is one this image prints.
has 'AXP2101 online' || fail "log has no 'AXP2101 online'"

simulate chips-missing --board custom --device 2:466:466:6:co5300
if has 'AXP2101 online'; then
    fail "log says 'AXP2101 online' with no power chip present"
fi
count="$(grep -caF 'AXP2101 not answering' "$OUT/$NAME.log" || true)"
[ "$count" = 1 ] || fail "expected one 'AXP2101 not answering' line, found $count"

log "logs and screenshots: $OUT"
if [ "${#FAILURES[@]}" -ne 0 ]; then
    for f in "${FAILURES[@]}"; do
        printf '[sim-boot] FAIL: %s\n' "$f" >&2
    done
    exit 1
fi
log "both runs passed"
