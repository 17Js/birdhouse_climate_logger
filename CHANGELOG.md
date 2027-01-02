# Changelog

All notable changes to the Birdhouse Climate Logger firmware are
documented here. Versioning is semantic: MAJOR = breaking change,
MINOR = new features, PATCH = bug fixes only.

## [2.6.0] — 2027-01-02

- **`calibrate_temperature`**: one-shot temperature calibration,
  the twin of the existing `calibrate_humidity`. Set it to
  `true` only with both sensors side by side: the next wake
  samples each sensor independently (at least 3 times,
  temperature averaged over the burst), folds each sensor's
  error against the inverse-variance fused temperature
  (SHT41 ±0.2 °C, BME280 ±0.5 °C) into the new
  `sht41_temperature_offset_c` / `bme280_temperature_offset_c`
  keys (clamped to ±10 °C, result clamped to −50..130 °C),
  saves `config.json`, and clears the flag. Same retry
  behaviour as humidity: a failed read or failed save leaves
  the flag on and the wake uncalibrated. Manual temperature
  offsets are now also applied on every wake, before the
  fused and delta columns.

## [2.5.0] — 2027-01-02

Bug-fix release from a full codebase audit. The largest batch of
fixes yet, so this is a minor (feature-equivalent) bump rather
than a patch:

- **Identity-file cleanup no longer deletes user files.** The
  stale-file sweep used any `_`-prefixed name as an identity
  marker, deleting e.g. `_notes.txt` or `_backup.bin` on the
  next wake. Only `_Firmware_v*`, `_Card_ID_*`, legacy
  `Card_ID_*`, and `_MAC_*` files are now considered.
- **`config_save()` writes all string values escaped**, and
  `log_level_serial`/`log_level_file`/`active_log_READ_ONLY`
  are validated on load, so a hand edit can no longer inject
  quotes into `config.json` and corrupt it on the next save.
- **Config parser hardening.** `json_get_number()` rejects
  `NaN`/`inf`/hex/trailing-junk values (a `NaN`
  `min_battery_voltage` previously disabled the battery
  shutoff); `json_get_bool()` matches whole tokens only;
  `json_get_string()` decodes `\uXXXX`; nested-value skipping
  uses a proper bracket stack. A present-but-invalid `card_id`
  no longer shadows a valid legacy `firmware_id`/`software_id`.
- **OTA updater.** The embedded-version scan now keeps looking
  past magic bytes whose version field is not a valid semver
  instead of giving up; `esp_ota_end()` failures abort the
  handle; filename comparisons no longer read past a `NUL`.
- **DS3231 12-hour mode** is converted properly instead of
  decoding PM hours as 32+. The peripheral-fail LED pattern
  now fires once per wake instead of twice when the RTC is
  dead (which also fails sensor init).
- **`birdhouse config validate`** now recognises the legacy
  `software_id`/`sample_interval_sec`/`active_log` keys and
  checks enum values and numeric ranges, not just types.
  Docs corrected where they disagreed with the code
  (`min_battery_voltage` rejection vs. clamping,
  `log_level_file` independence).

## [2.4.0] — 2027-01-01

- **Onboard LED indicators (GPIO 8).** New `status_led_indicators`
  config key (default `true`) enables blink patterns for special
  events: firmware update installed (3 fast blinks), new log file
  minted (2 fast), RTC/sensor registration failure (4 slow), SD
  mount failure (6 fast), battery shutoff or under-load skip (2
  long), data write failure (1 long), and update check-in (3 slow).
  Patterns run while the load rail is on and always leave the LED
  off; `false` disables them all.

## [2.3.1] — 2027-01-01

- **`firmware_id` renamed to `card_id`** in `config.json` (the value
  is unchanged). Old `firmware_id` and `software_id` keys are still
  honoured on load; the next save writes `card_id` only.
- **SD-update diagnostics.** When no update candidate is found the
  updater now logs it (and warns about any unrecognised `*.bin` in
  the card root) instead of failing silently, so a misnamed file
  is visible in the console log.
- **Fix: new log file minted on every simulated-deep-sleep cycle.**
  Power-on detection now uses the reset reason (`ESP_RST_POWERON`)
  instead of the wake cause, so deep-sleep timer wakes and simulated
  restarts append to the current log and only a true power-on mints
  a new file.

## [2.3.0] — 2027-01-01

- **Comments in `config.json`.** `//` line comments and
  `/* ... */` block comments are now ignored by the firmware
  (and by `birdhouse config validate`), and files the firmware
  regenerates carry explanatory comments. `tools/config.example.json`
  is commented throughout.

## [2.2.1] — 2027-01-01

- **Fix: intermittent main-task stack overflow.** Wakes sometimes
  panicked with "stack overflow in task main" right after the ADC
  read (the 3584-byte default main-task stack was marginal for
  the timestamp conversion). Raised `CONFIG_ESP_MAIN_TASK_STACK_SIZE`
  to 8192 in `sdkconfig.defaults`.

## [2.2.0] — 2027-01-01

- **Humidity averaging, manual offsets, and one-shot calibration.**
  New `humidity_averaging_enabled` / `humidity_average_samples`
  (default off / 3) average each sensor's humidity independently;
  `sht41_humidity_offset_rh` / `bme280_humidity_offset_rh`
  (default 0, ±20 %RH) add a per-sensor offset before fusion and
  deltas. New `calibrate_humidity` (default false) is one-shot:
  set it only with both sensors side by side, and the next wake
  folds each sensor's error against the inverse-variance fused
  humidity into its saved offset, then clears the flag, so it
  does not recalibrate once the sensors are apart. Surfaced in
  the debug console `info` output.

## [2.1.0] — 2026-12-30

- **Simulated deep sleep.** New `simulated_deep_sleep` config key
  (default false): when true, the shutdown path waits out
  `sample_interval_min` awake (USB port up) and then software-
  restarts instead of calling `esp_deep_sleep_start()`, so
  flashing/monitoring never races the wake window. Power draw
  is real; debugging aid only. Not honoured before
  `config.json` loads (no card), where real deep sleep still
  applies. Surfaced in the debug console `info` output.
- **Versioned SD firmware files, left in place.** SD updates
  now accept `firmware-<X.Y.Z>.bin` in the card root without
  renaming; with several present the highest version wins
  (numeric compare, so `1.10.0` beats `1.9.0`). The source file
  is no longer deleted after an install -- its embedded app
  version is read instead, and an image matching the running
  firmware is skipped, so a left-behind file is not re-flashed
  every wake. A legacy `firmware.bin` is used only when no
  versioned file is present. The embedded version is located by
  walking the ESP image segments to the `esp_app_desc`
  (`0xABCD5432`, version at offset 16), verified against real
  1.10.0/2.0.0 images; a misnamed file cannot trigger a
  same-version re-flash loop, and a file with no determinable
  version is skipped rather than installed blindly. The
  pre-existing install guards and the `esp_ota_end()` CRC check
  are unchanged: a power cut before
  `esp_ota_set_boot_partition()` leaves the current partition
  booting.
- 2.0.0 hardware verification completed: USB flash, SD downgrade
  to 1.10.0 (boots, then rolls back as designed -- pre-OTA
  firmware cannot check in), and a 2.0.0 SD update that booted
  pending-verify and checked in.

## [2.0.0] — 2026-12-28

- **SD-card firmware updates with A/B partitions and automatic
  rollback.** The flash is now used as 4 MB (was misreported as
  2 MB) with a custom `partitions.csv`: `ota_0` / `ota_1`
  (1700K each) plus an `otadata` slot, and bootloader rollback
  enabled. Drop a built `firmware.bin` at `/sdcard/firmware.bin`
  and the next wake flashes the inactive partition, points the
  bootloader at it, and deletes the file -- no USB, no racing
  the wake window. The version may be higher *or lower* than
  the running one. The new firmware checks in by writing a data
  row; if it never does (bad image, sensor hang, no card), the
  bootloader boots the previous partition instead. Updates are
  skipped while `wait_for_time_sync` or the debug console is
  active, while a previous update is still pending check-in,
  or when `sd_firmware_update` is false (new config key,
  default true). `tools/flash.sh` now flashes `ota_0` plus
  `ota_data_initial.bin` (4 MB) for USB development flashing.

## [1.10.0] — 2026-12-28

- **Configurable temperature and pressure units.** Two new
  `config.json` keys: `"temperature_unit"` (`"celsius"`,
  default, or `"fahrenheit"`) and `"pressure_unit"`
  (`"hpa"` / `"kpa"` / `"atm"` / `"pa"`, default `"atm"`).
  Internally everything stays canonical (deg C / Pa); conversion
  happens only at CSV-write time, so fusion and deltas are
  computed in deg C. The unit is baked into the column suffix
  (e.g. `sht41_temperature_f`, `bme280_pressure_kpa`) and into a
  `units:` note in each new file's header comment. Pressure
  decimals follow the unit (atm: 4, hPa/kPa: 2, Pa: integer).
  Existing files are not rewritten. `tools/analyze.py` now
  accepts every unit variant and normalises values to deg C /
  hPa, so files written under different settings can be mixed.

## [1.9.2] — 2026-12-28

Audit fixes. No behaviour change to the log format beyond
correcting the defects below.

- **Fix: CSV rows shifted by one column.** A shared `first` flag
  prepended `,` to every data row; header and rows now use
  separate flags.
- **Fix: DS3231 century bit and range checks.** The year
  register is masked with `& 0x7F` and out-of-range register
  values are rejected.
- **Fix: SD mount failure no longer wastes a sensor cycle.**
  The node now sleeps immediately after `sd_fail_hold_sec`.
- **Fix: config load/save robustness.** Config reads are no
  longer truncated at 1023 bytes; `timezone` values containing
  quotes, backslashes, or control characters are rejected on
  load; `config_save()` fsyncs and swaps via `config.json.bak`
  instead of remove-then-rename.
- **Fix: BME280 pressure failure kept the temperature reading**
  (only pressure becomes `-999.00`); `sensor_mgmt_read_all()`
  fails only when both sensors fail.
- **Fix: uncalibrated ADC fallback** uses the correct 3.1 V full
  scale, not 3.3 V.
- **Hardening: BME280 humidity compensation** verified against
  the Bosch SensorAPI and moved to int64 arithmetic to remove
  int32 overflow UB at legal 12-bit calibration extremes.
- **Fix: JSON config parsing** now uses a structural top-level
  scanner (skips nested values, decodes escapes including
  `\uXXXX`) instead of first-match substring search.
- **Fix: `tools/flash.sh`** gates on a fast `chip-id` pre-check
  (`--connect-attempts 1`) and fails fast on vanished ports;
  `tools/set_time.py` reuses `--timeout` for the port-wait phase.

## [1.9.1] — 2026-12-27

- **Debug console `info` completeness.** `cmd_info()` now also
  prints `sensor_columns`, `include_deltas`,
  `min_battery_voltage`, and `error_log_max_bytes`, so all
  config values set in 1.8.0/1.9.0 are visible from the console.
  No behaviour change.

## [1.9.0] — 2026-12-27

- **Sensor fusion and deltas (`sensor_columns`, `include_deltas`).**
  One `sensor_columns` setting chooses the temperature/humidity
  columns: `"both"` (default, previous behaviour), `"sht41"`,
  `"bme280"`, or `"fused"` -- a single `temperature_c` /
  `humidity_rh` pair computed as the inverse-variance weighted mean
  of the two sensors, using datasheet typical accuracies as 1-sigma
  uncertainties (SHT41 +-0.2 C / +-1.8 %RH; BME280 +-0.5 C / +-3
  %RH; fused sigma ~0.19 C / 1.52 %RH). If only one sensor reads OK
  the fused value is that sensor's; if both fail it is the -999.00
  sentinel. Pressure stays BME280-only and is omitted only for
  `"sht41"`. `include_deltas` independently appends
  `temperature_delta_c` and `humidity_delta_rh` (SHT41 minus BME280).
  The header comment of each new log file records the sensor mode
  (and the fusion weights). Fusion assumes both sensors see the
  same air. `tools/analyze.py` picks up the new columns (missing
  columns in older files read as no data).

## [1.8.0] — 2026-12-27

- **Battery shutoff (`min_battery_voltage`, default 3.5 V).**
  The battery is checked after mounting but before `config_load()`
  (so no config/identity/data/error-log writes happen on a weak
  battery) and again on the under-load reading just before each
  data write. Below the threshold -- or if the ADC read fails --
  the cycle is abandoned without writing. `0` disables the check;
  values are clamped to 0..4.2 V. Note the pre-load guard uses a
  raw key peek, so a custom threshold (including `0`) is honoured
  before any write. Sized for the XC6206 (assumed 3.3 V variant):
  its dropout is low (250 mV typ @ 100 mA for the 3.0 V type), so
  3.5 V keeps the output above the ESP32-C3/SD 2.7 V floor even
  out of regulation; the ~200 mA current limit is the tighter
  constraint during SD bursts. If your variant is not 3.3 V,
  re-derive the threshold from its datasheet dropout chart.

## [1.7.0] — 2026-12-27

- **`timestamp_mode` config option.** `"both"` (default, previous
  behaviour), `"utc"`, or `"local"` selects which timestamp
  column(s) the data log carries, saving roughly a third of the
  file when a single stamp suffices. The first line of each new
  log file is now a `#` comment recording the basis (and the
  timezone when local time is involved), the firmware version,
  and the hardware ID. `tools/analyze.py` skips the comment line
  and falls back to `timestamp_local` when `timestamp_utc` is
  absent.

## [1.6.1] — 2026-12-27

- **Documentation cleanup.** Corrected stale comments (I2C pins,
  BME280 humidity register, error-log rotation name) and removed
  an unused legacy pin macro. No behaviour change.

## [1.6.0] — 2026-12-27

- **SD-write disable switch (GPIO 4).** Connect GPIO 4 to 3.3 V
  (active HIGH, internal pull-down; open/unwired = enabled and
  draws ~0 current). Checked before the load rail is powered, on
  every wake: when on, the onboard LED (GPIO 8) lights and the
  device skips the load rail and the SD card entirely -- no data,
  config, identity, `analyze.py`, or error-log writes. Safe to
  remove/power the card while it is set. The switch is re-checked
  on every wake, so it can be cleared without a power cycle.
  Every wake logs the GPIO 4 level and the LED drive readback, so
  the switch state is provable from serial output alone.
- **Serial debug console** (`debug_console` in config.json):
  read-only `ls` / `tree` / `cat` / `info` / `config` / `time`
  over USB after each sample, with the SD card still mounted.
  Plus `tools/debug.py`, a host script that waits for the board
  and forwards these commands.
- **Data analysis script** (`tools/analyze.py`): terminal dashboard
  for the CSV logs (summary stats, SHT41-vs-BME280 comparison,
  quality checks, sparkline, hourly averages). The firmware embeds
  it and keeps a current copy at `/sdcard/data/analyze.py`.
- **Error log by version + hardware** (see 1.5.0): one lazy,
  timestamped `logs/errors_v<version>_<HID>.log` per firmware
  version and board, rotated at `error_log_max_bytes`.

## [1.5.0]

- **SD layout split: `data/` and `logs/`.** Data CSVs and the
  on-card `analyze.py` now live in `/sdcard/data/`; error/warning
  logs stay in `/sdcard/logs/`.
- **Error log named by firmware + hardware:** one
  `logs/errors_v<version>_<HARDWARE_ID>.log` per firmware version
  and board (rotated to `<name>.1`), instead of a single
  `errors.log` shared across versions/boards.
- **SHT41 first-read fix:** send the soft-reset (`0x94`) command
  after power-on, as the datasheet requires, so the first
  measurement succeeds instead of returning all-`0x27` garbage.
  Per-attempt retry detail is now debug-only; only a final failure
  is logged as an error.

## [1.4.1]

- **Fix: stack-protection panic in the error-log hook.**
  `event_log_vprintf()` allocated 1024+1200 bytes of stack buffers
  on every `ESP_LOG*` call, overflowing the main task stack on the
  first warning after `event_log_init()` — the device reboot-looped
  with the load rail on and never wrote a CSV. Buffers are now
  static. (Found via serial capture; no card was wiped to find it.)
- **Fix: trailing NUL byte in the on-card `analyze.py`.**
  `EMBED_TXTFILES` appends a terminating NUL, which was written
  verbatim to `/sdcard/logs/analyze.py` and made Python reject the
  file. Trailing NULs are now stripped before comparing/writing.

## [1.4.0]

- **On-card error log**: a single `logs/errors.log`, created lazily
  on the first qualifying event (no empty files per power-on),
  entries timestamped with wall-clock time, rotated to
  `errors.log.1` at `error_log_max_bytes` (default 65536). Contains
  errors and important warnings only (default `log_level_file:
  "warn"`). Separate from the data CSV.
- Configurable verbosity: `log_level_serial` and `log_level_file`
  in `config.json` (`none`/`error`/`warn`/`info`/`debug`/`verbose`).
- **New data-log file on power-on only** (deep-sleep timer wakes
  append), named with the full UTC timestamp
  (`FID_v<version>_YYYYMMDD_HHMMSS_<HID>.csv`). Controlled by
  `new_log_on_poweron` (default `true`); `false` reuses the current
  file on every wake. `active_log` was renamed to
  `active_log_READ_ONLY` (editing it has no effect), and a new
  `custom_log_name` field appends every wake to one user-named
  file when non-blank.
- Data CSVs now start with a header row, gain a `timestamp_fallback`
  column (1 when the RTC could not be read), and use one shared
  `-999.00` sentinel for every failed measurement, including the
  battery reading.
- One-time config-validation summary at boot (fields that were
  defaulted, clamped, or read from legacy keys), an `awake_hold_sec`
  reminder, and a hint when the SD card is missing and
  `wait_for_time_sync` therefore cannot be cleared.
- Unknown timezones fall back to UTC and are recorded in the
  error log.
- Added `tools/config.example.json`.
- `tools/analyze.py`: terminal dashboard for CSV logs (summary stats,
  SHT41-vs-BME280 comparison, data quality, sparkline, hourly
  averages, interactive view menu). The firmware embeds it and
  writes a copy to `/sdcard/logs/analyze.py` (write-if-changed).
- `tools/debug.py`: host script that polls for the USB port, resets
  the board, and drives the debug console from a local menu (plus
  `download` and non-interactive `--cmd` batch mode).
- Interactive serial debug console (`debug_console` in `config.json`,
  default `false`): after each sample it blocks with the SD card
  mounted and the load rail on until `q` — `ls`/`tree`/`cat` for the
  file tree, plus `info`, `config`, and `time`. Read-only and
  confined to `/sdcard`.
- SD mount retries (3 attempts, 2 s apart); on failure the device
  stays awake for `sd_fail_hold_sec` (default 10 s, built-in even
  with no card) before deep sleep, so it can always be flashed.

## [1.3.0]

- `awake_hold_sec` programming window, system-clock sync from the
  RTC (correct file metadata timestamps), `_`-prefixed identity
  files with preserved previous `_MAC_*` records.

## [1.2.0]

- Renamed "software ID" to firmware ID throughout; sample interval
  in fractional minutes; real deep sleep.

## [1.1.0]

- SD-card `config.json`, datestamped log files, identity files,
  UTC storage with local-time column and DST, serial time setting.

## [1.0.0]

- Initial working lifecycle: SHT41, BME280, DS3231, SD card over
  SPI, MOSFET-gated load rail, simulated deep sleep.
