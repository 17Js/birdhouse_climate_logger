# Changelog

All notable changes to the Birdhouse Climate Logger firmware are
documented here. Versioning is semantic: MAJOR = breaking change,
MINOR = new features, PATCH = bug fixes only.

## [1.4.0] — Unreleased

- **On-card error log** (`logs/errors/error_YYYYMMDD_HHMMSS_<HID>.txt`),
  one file per power-on, containing errors and important warnings
  only (default `log_level_file: "warn"`). Separate from the data CSV.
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
