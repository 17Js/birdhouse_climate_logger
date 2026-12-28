#!/bin/bash
# flash.sh — poll for the ESP32-C3, then flash immediately.
#
# The board deep-sleeps between samples and deep sleep takes the
# native USB interface down with it, so /dev/cu.usbmodem* simply
# doesn't exist most of the time -- "no port" almost always means
# "board is asleep", not "board is unplugged". Poll, don't probe
# once. The board is only awake for awake_hold_sec after each
# cycle (default 5 s; less if the card's config sets it lower),
# so flash in the same instant the port appears. On failure, keep
# polling for the next wake instead of giving up.
#
# For a generous programming window, set "awake_hold_sec": 120 in
# config.json and reset, or remove the SD card entirely (the
# sd_fail_hold_sec default of 10 s then applies).
#
# Usage: tools/flash.sh [--timeout SECONDS]   (default 180)
set -u
cd "$(dirname "$0")/.." || exit 1

PY=/Users/adam/.espressif/tools/python/v6.1.1/venv/bin/python
ESPTOOL=/Users/adam/.espressif/v6.1.1/esp-idf/components/esptool_py/esptool/esptool.py
NINJA=/Users/adam/.espressif/tools/ninja/1.12.1/ninja
TIMEOUT=180
[ "${1:-}" = "--timeout" ] && TIMEOUT="${2:-$TIMEOUT}"

"$NINJA" -C build || exit 1

deadline=$((SECONDS + TIMEOUT))
attempt=0
while [ "$SECONDS" -lt "$deadline" ]; do
    # Re-scan /dev every iteration (glob word lists can expand only
    # once per loop entry, and the wake window is sub-second).
    p=$(ls -d /dev/cu.usbmodem* /dev/cu.usbserial* /dev/tty.usbmodem* 2>/dev/null | head -1)
    if [ -n "$p" ]; then
        attempt=$((attempt + 1))
        echo "PORT UP: $p (attempt $attempt) -- flashing"
        "$PY" "$ESPTOOL" --chip esp32c3 -p "$p" -b 460800 \
            --before default-reset --after hard-reset write-flash \
            --flash-mode dio --flash-size 2MB --flash-freq 80m \
            0x0     build/bootloader/bootloader.bin \
            0x8000  build/partition_table/partition-table.bin \
            0x10000 build/birdhouse_climate_logger.bin
        rc=$?
        # "Hash of data verified." + "Hard resetting via RTS pin..."
        # in the output above is the confirmation, not just exit 0.
        if [ "$rc" -eq 0 ]; then
            echo "Flash complete."
            exit 0
        fi
        echo "Flash via $p failed (exit $rc); polling for the next wake..."
    fi
    sleep 1
done
echo "No successful flash within ${TIMEOUT} s (port seen $attempt time(s))."
exit 1
