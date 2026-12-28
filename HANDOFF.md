# HANDOFF — Birdhouse Climate Logger (ESP32-C3)

Workspace: `/Users/adam/Documents/birdhouse_climate_logger`. Read
`README.md`, `CHANGELOG.md`, and `main/*.h` before changing anything.
This file is intentionally terse: it holds only what cannot be
re-derived from the repo or git history. Do not commit, push, or
flash unless the user asks.

## Current state (2026-12-27)

- **Firmware 1.9.0 is implemented, built, flashed, and verified**
  (hash-verified by esptool; boots; SD mounts). It is **not
  committed**: HEAD is still `Release 1.8.0` (`8c04713`).
- Uncommitted: `CHANGELOG.md`, `CMakeLists.txt` (version 1.9.0),
  `README.md`, `main/config_manager.c/.h`, `main/sd_card_manager.c`,
  `main/sensor_manager.c/.h`, `tools/analyze.py`,
  `tools/config.example.json`, plus new `tools/flash.py`,
  `tools/flash.sh`, `tools/monitor.py`.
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
- **Flash with `tools/flash.py` only** (IDF venv Python):
  `~/.espressif/tools/python/v6.1.1/venv/bin/python tools/flash.py`
  It polls `/dev` every 20 ms and flashes in-process. Why the
  bespoke script: the card's `awake_hold_sec` is effectively 0, so
  the USB port is up for only ~194 ms per ~60 s wake. `flash.py`
  handles this via the `tty.usbmodem*` node (the `cu.` node reports
  EBUSY), non-exclusive port opens (ESPLoader hardcodes
  `exclusive=True` — monkeypatched), and
  `detect_chip` -> `run_stub` -> `write_flash` at 115200.
  `tools/flash.sh` (shell + `esptool.py`) is a fallback only and
  will miss the window on this card's config.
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
