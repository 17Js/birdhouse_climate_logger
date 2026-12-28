# HANDOFF — Birdhouse Climate Logger (ESP32-C3)

Workspace: `/Users/adam/Documents/birdhouse_climate_logger`. Read
`README.md`, `CHANGELOG.md`, and `main/*.h` before changing anything.
This file is intentionally terse: it holds only what cannot be
re-derived from the repo or git history. Do not commit, push, or
flash unless the user asks.

## Current state (2026-12-27)

- **Firmware 1.9.0 is implemented, built, flashed, verified,
  committed (`fff21a2`), and pushed to `origin/main`.**
- Patch release 1.9.1 — `main/debug_console.c` (`cmd_info()`
  now also prints `sensor_columns`, `include_deltas`,
  `min_battery_voltage`, and `error_log_max_bytes`), version
  bump in `CMakeLists.txt`, and a `CHANGELOG.md` entry. Flashed
  and hash-verified 2026-12-28 (needed the SD card removed first
  to get the 10 s `sd_fail_hold_sec` window; with the card in,
  the node lives only ~0.2 s and no subprocess flash can land).
  Committed and pushed to `origin/main`.
- 1.9.0 feature: `sensor_columns` (`"both"` default / `"sht41"` /
  `"bme280"` / `"fused"`) and `include_deltas` (bool). `"fused"`
  writes one `temperature_c`/`humidity_rh` pair: inverse-variance
  weighted mean using datasheet typical accuracies as 1-sigma
  uncertainties (SHT41 +-0.2 C / +-1.8 %RH; BME280 +-0.5 C / +-3
  %RH — constants in `main/sensor_manager.h`). Deltas are
  `temperature_delta_c`/`humidity_delta_rh` (SHT41 minus BME280),
  independent of `sensor_columns`. One-sensor-fails fallback and
  sentinel rules are documented in README/CHANGELOG. Fusion assumes
  both sensors see the same air — flag this if the user proposes
  fusing sensors stationed apart.
- `tools/analyze.py` knows the new columns; missing columns in old
  files read as no-data.

## Build / flash / monitor (verified working)

- Build: `IDF_PATH=/Users/adam/.espressif/v6.1.1/esp-idf
  IDF_TOOLS_PATH=/Users/adam/.espressif/tools
  /Users/adam/.espressif/tools/ninja/1.12.1/ninja -C build`
  (bare ninja fails: `IDF_PATH` unset; `idf.py`/export.sh fail:
  IDF venv missing).
- **Flash with `tools/flash.sh`** (builds via ninja, then polls
  `/dev/cu.usbmodem*` every 0.2 s and runs the esptool subprocess
  with `--before default-reset --after hard-reset`, retrying on
  every failure until `--timeout` expires; default 180 s). cu.
  nodes only — not tty. Do not resurrect the deleted in-process
  `tools/flash.py`: its grab-the-port / pre-opened-handle design
  still lost the race against the ~0.2 s wake window (probe-
  measured: node lives 0.20–0.24 s per ~60 s wake), and the plain
  subprocess approach is what originally worked. For a reliable
  flash, lengthen the window first: remove the SD card
  (`sd_fail_hold_sec`, default 10 s) or set `awake_hold_sec: 120`
  in config.json and reset.
- **Easiest flash window**: remove the SD card — `sd_fail_hold_sec`
  (default 10 s) then holds the board awake. (That is also why an
  "SD mount failure" appeared in a monitor run: the user removed
  the card on purpose.)
- Monitor: `tools/monitor.py` (IDF venv Python) — sleep-aware:
  polls for the port, prints while awake, reopens on next wake,
  forwards typed input. `--reset`, `--log`, `--timeout` options.
- **On USB power the battery ADC reads ~0.01 V** (divider is fed
  from the battery, not the USB rail), so the 1.8.0
  `min_battery_voltage` shutoff correctly aborts every cycle with
  no SD writes. Logging happens on battery power, or with
  `min_battery_voltage: 0`.

## Preferences / gotchas

- Terminology: **firmware**, never "software". Semver:
  major=breaking, minor=features, patch=bug fixes.
- "Suggest only" means design discussion, no implementation.
  For flash/review requests use short, single tool calls.
- AI crediting: `CREDITS.md` + README credit Muse Glimmer 1.5
  (majority/most useful) plus Qwen3.8, Qwen3 Coder, Gemma 4. Keep.
- GPIO 8 status LED polarity was disputed; user said "leave that
  alone". Do not revisit unless asked.
- SD-write disable switch (GPIO 4) parks the board awake with LED
  lit. `main/*.c` and README hold the full pin map, lifecycle,
  config quirks, and XC6206 regulator notes — do not re-assert
  the old "3.3 V LDO needs 3.6-3.8 V" advice.
