# HANDOFF — Birdhouse Climate Logger (ESP32-C3)

Workspace: `/Users/adam/Documents/birdhouse_climate_logger`. Read
`README.md`, `CHANGELOG.md`, and `main/*.h` before changing anything.
This file is intentionally terse: it holds only what cannot be
re-derived from the repo or git history. Do not commit, push, or
flash unless the user asks.

## Current state (2026-12-30)

- **1.9.2, 1.10.0 and 2.0.0 are committed, pushed, flashed and
  hardware-verified.** 2.0.0: USB flash via `tools/flash.sh`
  (4 MB + `ota_data_initial.bin` at 0xf000 + app at 0x20000,
  `partitions.csv` with `ota_0` 0x20000 / `ota_1` 0x1d0000,
  1700K each, bootloader rollback via `sdkconfig.defaults`);
  SD downgrade to 1.10.0 booted then rolled back as designed
  (pre-OTA firmware cannot check in); a 2.0.0 SD update booted
  pending-verify and logged "Check-in: 2.0.0 confirmed valid".
  `main/ota_manager.c` flashes a candidate after
  `config_load()`; check-in = successful data write
  (`ESP_OTA_IMG_PENDING_VERIFY` -> `mark_app_valid_cancel_rollback`);
  skips while `wait_for_time_sync` / `debug_console` active or
  pending verify; `sd_firmware_update` config key (default true).
- **2.1.0 committed, pushed and hardware-verified (2026-12-30):**
  `simulated_deep_sleep` config key
  (stay awake `sample_interval_min`, then `esp_restart()`
  instead of deep sleep) and versioned `firmware-<X.Y.Z>.bin`
  SD updates (highest version wins, source file left in place,
  embedded `esp_app_desc` version at segment offset 16 used to
  skip same-version re-flashes; legacy `firmware.bin` only as
  fallback). The embedded-version reader was host-tested
  against the real 1.10.0/2.0.0 images (first attempt used
  the wrong magic/offset and was caught; a second bug, ~8 KB
  of scanner buffers on the main task stack, was caught by the
  first hardware test and moved to static storage). Hardware
  checks done: versioned-file highest-wins + same-version skip,
  versioned install + check-in, and simulated-sleep cycles.
  Housekeeping: the only local firmware image is
  `builds/firmware-2.1.0.bin` (release asset; older test
  images deleted) and monitor captures live in `logs/`;
  `builds/` and `logs/` contents are gitignored, only their
  `.gitkeep` files are tracked.
- **`tools/birdhouse.py` (uncommitted, tested 2026-12-30):** unified
  front-end delegating to the existing tools as subprocesses
  (`flash`, `build [--release]` -> `builds/firmware-<VERSION>.bin`,
  `monitor` defaulting `--log` to `logs/monitor.log`, `debug`,
  `time`, `analyze` forwarding all args verbatim, `config
  validate|example`, `ports`; interactive menu with no args).
  Serial tools run under the IDF venv Python (`BIRDHOUSE_PYTHON`
  override). Two bugs found and fixed during testing: argparse
  `REMAINDER` swallowed leading `analyze` flags, and the menu
  exited after one subcommand instead of looping back.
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

## Testing visibility protocol (user requirement)

The user does not want to be out of the loop during testing.
Whenever an agent builds, flashes, monitors, or runs any test:

1. Run through `tools/birdhouse.py` (not bare ninja/`flash.sh`),
   so the run is teed to `logs/birdhouse-<timestamp>-<command>.log`
   and that log opens in the default editor at start (build/flash/
   monitor/debug/time; quick commands are logged but not opened).
   Do NOT set `BIRDHOUSE_NO_OPEN` / `--no-open` for user-facing
   test runs -- only for headless regression checks where opening
   an editor would be pure noise, and say so when doing it.
2. In the final report, name the log file(s) created so the user
   can open/re-read them, and quote the key lines (exit code,
   `Hash of data verified.`, check-in lines) rather than only a
   summary. If a test unexpectedly flashes (port was up during a
   `--timeout` probe), say so immediately -- it happened once
   during the 2026-12-30 visibility work.
3. Standalone `tools/flash.sh` does the same on its own
   (`logs/flash-<timestamp>.log`, opened unless
   `BIRDHOUSE_TEE_ACTIVE`/`BIRDHOUSE_NO_OPEN` is set).
4. This is in addition to, not instead of, reporting results in
   chat; the log is the auditable record.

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
