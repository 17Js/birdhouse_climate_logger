#!/bin/bash
# flash.sh — poll for the ESP32-C3, then flash immediately.
#
# The board deep-sleeps between samples and deep sleep takes the
# native USB interface down with it, so /dev/cu.usbmodem* simply
# doesn't exist most of the time -- "no port" almost always means
# "board is asleep", not "board is unplugged". Poll, don't probe
# once. The board is only awake briefly after each cycle (with the
# card's current config the node lives only ~0.2 s per ~60 s wake;
# with the default awake_hold_sec of 5 s it stays up longer), so
# poll tightly and flash in the same instant the port appears. On
# failure, retry on the next appearance -- no dedup, no give-up
# until the timeout expires.
#
# cu.* nodes only: on macOS the cu (callout) node is the one to
# open for output and for the RTS/DTR reset pulse; tty.* is the
# terminal node and can misbehave for flashing.
#
# For a generous programming window, set "awake_hold_sec": 120 in
# config.json and reset, or remove the SD card entirely (the
# sd_fail_hold_sec default of 10 s then applies).
#
# Usage: tools/flash.sh [--timeout SECONDS]   (default 180)
#
# Visibility: when run standalone, everything is teed to
# logs/flash-<timestamp>.log and that file is opened at start so
# the build/flash can be watched live. When birdhouse.py drives
# this script it sets BIRDHOUSE_TEE_ACTIVE and tees/opens its
# own log instead; BIRDHOUSE_NO_OPEN=1 suppresses opening.
set -u
cd "$(dirname "$0")/.." || exit 1

LOG="logs/flash-$(date +%Y%m%d-%H%M%S).log"
mkdir -p logs
export PYTHONUNBUFFERED=1  # esptool/ninja output must not sit
                           # in a block buffer while piped to tee
if [ -z "${BIRDHOUSE_TEE_ACTIVE:-}" ]; then
    exec > >(tee -a "$LOG") 2>&1
    TEE_PID=$!
    trap 'wait "$TEE_PID" 2>/dev/null || true' EXIT
fi
echo "# flash.sh $(date '+%Y-%m-%dT%H:%M:%S')  args: $*"
if [ -z "${BIRDHOUSE_TEE_ACTIVE:-}" ] && [ -z "${BIRDHOUSE_NO_OPEN:-}" ] && command -v open >/dev/null 2>&1; then
    open "$LOG" &
fi

PY=/Users/adam/.espressif/tools/python/v6.1.1/venv/bin/python
ESPTOOL=/Users/adam/.espressif/v6.1.1/esp-idf/components/esptool_py/esptool/esptool.py
NINJA=/Users/adam/.espressif/tools/ninja/1.12.1/ninja
TIMEOUT=180
[ "${1:-}" = "--timeout" ] && TIMEOUT="${2:-$TIMEOUT}"

export IDF_PATH=/Users/adam/.espressif/v6.1.1/esp-idf
export IDF_TOOLS_PATH=/Users/adam/.espressif/tools
"$NINJA" -C build || exit 1

deadline=$((SECONDS + TIMEOUT))
attempt=0
while [ "$SECONDS" -lt "$deadline" ]; do
    # Re-scan /dev every iteration (glob word lists can expand only
    # once per loop entry, and the wake window is sub-second).
    p=$(ls -d /dev/cu.usbmodem* /dev/cu.usbserial* 2>/dev/null | head -1)
    if [ -n "$p" ]; then
        attempt=$((attempt + 1))
        echo "PORT UP: $p (attempt $attempt) -- verifying ESP32-C3"
        # Gate on chip-id first: the glob above can pick up any
        # /dev/cu.usb* device, not just this board, and esptool's
        # default 7 connect attempts can block for many seconds on
        # a port that vanished with the deep sleep. --connect-
        # attempts 1 makes both the probe and the flash fail fast
        # so the loop polls again instead of sitting on a dead port.
        # (esptool also refuses to write a non-matching chip, but
        # the probe avoids wasting a reset + stub load on it.)
        if ! "$PY" "$ESPTOOL" --chip esp32c3 -p "$p" \
                --connect-attempts 1 --before default-reset --after hard-reset \
                chip-id >/dev/null 2>&1; then
            echo "  not a reachable ESP32-C3 on $p; polling for the next wake..."
            sleep 0.2
            continue
        fi
        echo "  ESP32-C3 confirmed -- flashing"
        # A/B OTA layout (partitions.csv): USB flashing lands in
        # ota_0 and ota_data_initial.bin marks it the valid boot
        # partition, so this works regardless of the current
        # rollback state. The SD-card update path then alternates
        # ota_0 <-> ota_1 from here.
        "$PY" "$ESPTOOL" --chip esp32c3 -p "$p" -b 460800 \
            --connect-attempts 1 --before default-reset --after hard-reset write-flash \
            --flash-mode dio --flash-size 4MB --flash-freq 80m \
            0x0     build/bootloader/bootloader.bin \
            0x8000  build/partition_table/partition-table.bin \
            0xf000  build/ota_data_initial.bin \
            0x20000 build/birdhouse_climate_logger.bin
        rc=$?
        # "Hash of data verified." + "Hard resetting via RTS pin..."
        # in the output above is the confirmation, not just exit 0.
        if [ "$rc" -eq 0 ]; then
            echo "Flash complete."
            exit 0
        fi
        echo "Flash via $p failed (exit $rc); polling for the next wake..."
    fi
    sleep 0.2
done
echo "No successful flash within ${TIMEOUT} s (port seen $attempt time(s))."
echo "(full output: $LOG)"
exit 1
