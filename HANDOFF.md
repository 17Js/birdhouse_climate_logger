# HANDOFF — Birdhouse Climate Logger (ESP32-C3)

Workspace: `/Users/adam/Documents/birdhouse_climate_logger`. Read
`README.md`, `CHANGELOG.md`, and `main/*.h` before changing anything.
This file is intentionally terse: it holds only what cannot be
re-derived from the repo or git history. Do not commit, push, or
flash unless the user asks.

## Current state (2026-12-28)

- **1.9.2 (audit fixes) and 1.10.0 (configurable
  `temperature_unit` / `pressure_unit`) are committed and
  pushed; 1.10.0 was flashed and verified on the card
  (pressure in atm, 0.9750).**
- **2.0.0 SD-card A/B updates implemented, build-verified,
  committed and pushed (2026-12-28), but NOT yet flashed or
  hardware-verified** — the user was away from the machine, so
  no USB port was available. `partitions.csv`
  (custom, 4 MB flash, `ota_0` 0x20000 / `ota_1` 0x1d0000,
  1700K each, `otadata` 0xf000), bootloader rollback enabled
  via `sdkconfig.defaults` (`sdkconfig` itself is gitignored).
  `main/ota_manager.c`: `/sdcard/firmware.bin` -> inactive slot
  after `config_load()`; check-in = successful data write
  (`ESP_OTA_IMG_PENDING_VERIFY` -> `mark_app_valid_cancel_rollback`).
  Skips while `wait_for_time_sync` / `debug_console` active or
  pending verify; `sd_firmware_update` config key (default
  true). `tools/flash.sh` now writes 4 MB + `ota_data_initial.bin`
  at 0xf000 + app at 0x20000. First USB flash rewrites the
  partition table (old factory app at 0x10000 is replaced by
  `otadata`). Verification still owed: USB-flash 2.0.0, then
  drop the 1.10.0 bin as `firmware.bin` and watch install +
  check-in, then drop 2.0.0 back.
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
