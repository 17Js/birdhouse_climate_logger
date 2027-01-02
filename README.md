# Birdhouse Climate Logger

A low-power environmental logger for an **ESP32-C3 (Super Mini)**. It
wakes from deep sleep, switches on the sensor and SD-card power rail,
takes one reading, appends a row to a CSV file on a microSD card, and
goes back to sleep.

The code was written with AI assistance (see
[CREDITS.md](CREDITS.md)); the hardware, wiring, and testing were
done by the author. It's an early-stage project: it runs on real
hardware, but the on-card file format may still change.

## Quick start

You need ESP-IDF v6.1.1 and an SD card formatted as FAT.

1. Build and flash with the front-end tool:

   ```sh
   python3 tools/birdhouse.py flash
   ```

   It builds, then waits for the board to wake and flashes it.
   A build/flash log opens in your editor so you can watch it.
   If the port never appears, the board is probably asleep —
   see [Troubleshooting](#troubleshooting).
2. Put a `config.json` on the card (copy
   `tools/config.example.json` if you don't have one). The first
   boot writes a default if there isn't one.
3. Set the clock once, with `python3 tools/birdhouse.py time`
   (see [Setting the time](#setting-the-time)).
4. Read the data with `python3 tools/birdhouse.py analyze /path/to/data/`.

Everything else in this README is the detail behind those steps.

## Features

- **Two sensors on I2C, logged separately:**
  - SHT41 — temperature + relative humidity (address `0x44`)
  - BME280 — temperature, humidity, and pressure (address `0x76` or `0x77`; chip ID `0x60`)

  The sensors are kept separate in the log because they may be
  placed in different spots. A single combined reading is
  available with `"sensor_columns": "fused"` (see
  [Configuration](#configuration)).
- **DS3231 RTC** — the real-time clock always stores **UTC**. Local time
  (with daylight-saving rules) is derived at capture time from the
  configured timezone, and both UTC and local timestamps are logged.
- **Battery monitor** — ADC1 on GPIO 0 through a 100 kΩ / 68 kΩ divider.
- **SD card over native hardware SPI** — one burst write per wake; no
  flash buffering.
- **Real deep sleep** between samples, with a fractional-minute interval
  (e.g. `0.25` = every 15 seconds).
- **SD-card configuration** in `config.json` — firmware ID, sample
  interval, timezone, time-sync requests, and a programming hold window.
- **Identity files** in the SD root identifying the firmware version,
  the chip (MAC), and the firmware ID, plus a new timestamped log
  file per power-on in `data/` and version-tagged error logs in `logs/`.
- **Serial time setting** — set the RTC from the USB terminal, manually
  or with `tools/set_time.py`.

## Hardware

| GPIO | Function | Notes |
| :--- | :--- | :--- |
| 0 | Battery monitor (ADC) | ADC1 only — GPIO 0/1/3/4 are ADC1 |
| 1 | I2C SDA | SHT41, BME280, DS3231 |
| 2 | SPI MOSI (SD card) | Native hardware SPI; strapping pin |
| 3 | I2C SCL | SHT41, BME280, DS3231 |
| 5 | MOSFET gate | Controls the switched "load rail" |
| 6 | SPI SCK (SD card) | Native hardware SPI |
| 7 | SPI MISO (SD card) | Native hardware SPI |
| 4 | SD-write disable switch | Active HIGH, internal pull-down: jumper to 3.3 V to suppress all SD writes. Open/unwired = enabled (draws ~0 current). Checked before the load rail powers on, every wake. |
| 8 | Status LED (onboard) | Lit while the SD-write disable switch is on. Driven directly by the ESP32, not the load rail. |
| 9 | *Unused* | Legacy I2C SDA; left high-Z. Do not use for I2C — GPIO 2/8/9 are strapping pins sampled at reset, before firmware runs. |

**Disabling SD writes:** connect GPIO 4 to 3.3 V (a switch or jumper). On the next wake the firmware lights the onboard LED and parks awake — load rail off, SD card never mounted, no data, config, identity, `analyze.py`, or error-log writes — and stays parked (LED lit) until GPIO 4 goes low again, then resumes the normal cycle immediately. This is the safe way to remove or power-cycle the card. Trade-off: the chip stays awake and draws current while parked, instead of deep-sleeping between re-checks.

Other hardware facts the firmware relies on:

- The sensor and SD-card rail is switched by a MOSFET on GPIO 5. The
  firmware drives the rail pins high-Z with internal pull-ups disabled
  before powering it down, so the SD holder's pull-ups and sensor
  pull-ups/pull-downs do not back-feed the rail.
- I2C runs at 100 kHz. External 2.2 kΩ pull-ups from SDA/SCL to the
  switched rail are installed.
- The BME280 breakout's CSB/SDO pins are left unconnected at the ESP
  side; the breakout must present I2C mode (chip address `0x76`).
- The console is the native USB Serial/JTAG port (no external UART).
  `sdkconfig.defaults` makes it the primary console so the serial
  time-set prompt can read input.

## How a cycle works

1. Wake from deep sleep.
2. Set GPIO 5 HIGH (load rail on), wait 100 ms for the rail to settle.
3. Mount the SD card; load `config.json`; apply the timezone.
4. Init the DS3231 (it owns the I2C bus; sensors join afterwards).
   Factory-default (year 2000) clocks are seeded once from the build
   time, and the system clock is synced from the RTC so file metadata
   on the card gets real timestamps.
5. If `wait_for_time_sync` is true, block at a serial time-set prompt.
6. Write the extensionless identity files (see below).
7. Read SHT41, BME280, battery voltage, and the RTC timestamp.
8. Append one row to the active log, unmount the SD card, de-init
   I2C/SPI, power the rail down.
9. Optionally hold awake for `awake_hold_sec`, then deep-sleep for
   `sample_interval_min` minutes.

A failed sensor does not abort the cycle: its fields are logged as
`-999.00` instead of a plausible-looking value.

## SD card layout

The card is FAT-formatted and mounted at `/sdcard`. On first boot the
firmware writes a default `config.json` if none exists.

```
/sdcard/
├── _Firmware_v2.5.0          extensionless identity files (see below)
├── _MAC_10003BDCB594
├── _Card_ID_BIRDHOUSE-01
├── config.json
├── firmware-<X.Y.Z>.bin    optional: pending SD firmware update (see below)
├── data/
│   ├── BIRDHOUSE-01_v2.5.0_20261227_060726_ESP32C3-10003BDCB594.csv  (one per power-on)
│   └── analyze.py            on-card copy of tools/analyze.py
└── logs/
    └── errors_v2.5.0_ESP32C3-10003BDCB594.log  error/warning log (created on first error)
```

### Identity files (SD root)

Written only when missing or changed, so they don't wear the card:

| File | Content |
| :--- | :--- |
| `_Firmware_v<X.Y.Z>` | The firmware version (from the top-level `CMakeLists.txt`) |
| `_MAC_<12 hex digits>` | The chip's MAC address. **Previous** `_MAC_*` files are preserved, as a record of every device that has used the card. |
| `_Card_ID_<card_id>` | The `card_id` from `config.json` (default `BIRDHOUSE-01`) |

Stale `_`-prefixed files from a previous card ID or
version are deleted, except preserved `_MAC_*` files. The leading `_`
makes them sort before `config.json`, `data/`, and `logs/`.

### Log files

A **new log file on every power-on** (deep-sleep timer wakes and simulated deep-sleep restarts append to the current one), under `data/`:

```
<CARD_ID>_v<version>_YYYYMMDD_HHMMSS_<HARDWARE_ID>.csv
```

`YYYYMMDD_HHMMSS` is the **UTC timestamp of the entry**, so files
never collide across power-ons on the same day. The current name is
recorded in `config.json` as `active_log_READ_ONLY` — **read-only**,
editing it has no effect. With `"new_log_on_poweron": false` the
current file is reused on every wake (until the firmware ID,
version, or hardware ID changes). A non-blank `"custom_log_name"`
overrides all of this: every wake appends to that one file. A
timestamp that cannot be parsed goes to
`data/nodate_<HARDWARE_ID>.csv`.

### Error log

Separate from the data CSVs, in `logs/`: one
`errors_v<version>_<HARDWARE_ID>.log` per firmware version and
board — a new firmware or a different board starts a fresh error
log instead of appending to a stale one. It is created lazily on
the first qualifying event (a clean boot leaves no empty file),
each entry is prefixed with a wall-clock timestamp, and when it
reaches `error_log_max_bytes` (default `65536`) it is rotated to
`<name>.1` and a fresh log starts. It contains only errors and
important warnings (the `log_level_file` verbosity level, default
`"warn"`) — routine lifecycle chatter stays on serial only. Events
before the SD card is ready are buffered in RAM and flushed when
the hook is installed; events with no SD card are dropped from the
file (serial still shows them).

### Log format

A `#` comment line noting the timestamp basis, then a header row,
then one row per wake:

```
# Birdhouse Climate Logger | timestamps: utc+local (America/New_York / EST5EDT,M3.2.0/2,M11.1.0/2) | firmware v2.5.0 | ESP32C3-10003BDCB594
timestamp_utc,timestamp_local,sht41_temperature_c,sht41_humidity_rh,bme280_temperature_c,bme280_humidity_rh,bme280_pressure_atm,battery_voltage,timestamp_fallback
2026-12-27 06:07:26,2026-12-27 01:07:26,22.74,43.15,22.61,36.43,0.9915,4.51,0
```

`timestamp_mode` in `config.json` selects the timestamp column(s):
`"both"` (default, above), `"utc"` (only `timestamp_utc`), or
`"local"` (only `timestamp_local`) — the first line then reads
`timestamps: utc` or `timestamps: local (<timezone> / <POSIX TZ>)`.

`sensor_columns` selects the sensor columns (see Configuration):
`"both"` (default, above), `"sht41"`, `"bme280"`, or `"fused"`
(a single `temperature_c`/`humidity_rh` pair, inverse-variance
weighted by datasheet typical accuracy, plus
`bme280_pressure_<unit>`, suffix per `pressure_unit`). With `"include_deltas": true` the row also
carries `temperature_delta_c` and `humidity_delta_rh`
(SHT41 − BME280). The first line of each new log file records the
sensor choice (`sensors: ...`), so files written under different
settings stay labelled. Changing `sensor_columns` or
`include_deltas` only affects files minted after the change;
appending to an existing file keeps its original header.

| Column | Unit | Notes |
| :--- | :--- | :--- |
| `timestamp_utc` | `YYYY-MM-DD HH:MM:SS` | From the DS3231, always UTC |
| `timestamp_local` | `YYYY-MM-DD HH:MM:SS` | Same instant, in the configured timezone (DST-aware) |
| `sht41_temperature_c` / `sht41_humidity_rh` | °C / %RH | |
| `*_temperature_c` or `*_temperature_f` / `*_humidity_rh` / `bme280_pressure_<hpa\|kpa\|atm\|pa>` | per `temperature_unit` / %RH / per `pressure_unit` | Temperature and pressure column suffixes follow the configured units; see Configuration. |
| `battery_voltage` | V | At the divider input |
| `timestamp_fallback` | 0 / 1 | `1` when the RTC could not be read and the timestamp(s) are the `1970-01-01 00:00:00` fallback |

All numeric fields use two decimal places, except pressure, whose decimals follow the unit (atm: 4, hPa/kPa: 2, Pa: integer). Any failed measurement
(sensor or battery) is the shared sentinel `-999.00`, printed in the column's own format.

## Configuration

`/sdcard/config.json` — hand-editable JSON. The firmware rewrites it
atomically (temp file + rename) when it changes a flag or the active
log. Invalid or missing fields fall back to defaults.

Comments are supported in `config.json`: `//` to end of line and `/* ... */` blocks are ignored by the firmware (and by `birdhouse config validate`). Files the firmware regenerates come with explanatory comments.
```json
{
  "card_id": "BIRDHOUSE-01",
  "sample_interval_min": 0.25,
  "timezone": "America/New_York",
  "timestamp_mode": "both",
  "sensor_columns": "both",
  "include_deltas": false,
  "humidity_averaging_enabled": false,
  "humidity_average_samples": 3,
  "sht41_humidity_offset_rh": 0,
  "bme280_humidity_offset_rh": 0,
  "calibrate_humidity": false,
  "sht41_temperature_offset_c": 0,
  "bme280_temperature_offset_c": 0,
  "calibrate_temperature": false,
  "temperature_unit": "celsius",
  "pressure_unit": "atm",
  "sd_firmware_update": true,
  "min_battery_voltage": 3.5,
  "wait_for_time_sync": false,
  "awake_hold_sec": 5,
  "sd_fail_hold_sec": 10,
  "log_level_serial": "info",
  "log_level_file": "warn",
  "new_log_on_poweron": true,
  "custom_log_name": "",
  "active_log_READ_ONLY": "BIRDHOUSE-01_v2.5.0_20261227_060726_ESP32C3-10003BDCB594.csv",
  "debug_console": false,
  "simulated_deep_sleep": false,
  "status_led_indicators": true,
  "error_log_max_bytes": 65536
}
```

| Key | Type | Default | Meaning |
| :--- | :--- | :--- | :--- |
| `card_id` | string | `BIRDHOUSE-01` | Card/installation ID. Used in the `_Card_ID_*` file and log filenames. No `/ \ : * ? " < > \|`, control characters, or leading/trailing whitespace; max 31 chars. Changing it starts a new log file on the next wake. |
| `sample_interval_min` | number | `1.0` | Minutes between samples; fractional values allowed (`0.5` = 30 s). Clamped to `0.05`–`1440`. |
| `timezone` | string | `America/New_York` | IANA-style name from the built-in table (below) or a raw POSIX TZ string. Unknown names fall back to UTC. |
| `timestamp_mode` | string | `"both"` | Timestamp column(s) in the data log: `"both"` (UTC + local), `"utc"`, or `"local"`. Invalid values keep `"both"`. The first line of each new log file records the choice. |
| `sensor_columns` | string | `"both"` | Which temperature/humidity columns the data log carries: `"both"` (SHT41 and BME280 columns as-is), `"sht41"` or `"bme280"` (only that sensor), or `"fused"` (one `temperature_c` / `humidity_rh` pair — the inverse-variance weighted mean of the two sensors, using each sensor's datasheet typical accuracy as its 1-σ uncertainty: SHT41 ±0.2 °C / ±1.8 %RH, BME280 ±0.5 °C / ±3 %RH). Pressure is BME280-only: written for `"both"`/`"bme280"`/`"fused"`, omitted for `"sht41"`. Invalid values keep `"both"`. Fusion assumes both sensors see the same air; if they are stationed apart, the fused value is a weighted average of two places, not the truth at either one. If only one sensor reads OK the fused value is that sensor's; if both fail, `-999.00`. |
| `humidity_averaging_enabled` | bool | `false` | Average each sensor's humidity over `humidity_average_samples` independent readings per wake. Temperature and pressure still come from a single reading; failed readings are excluded from the average. |
| `humidity_average_samples` | number | `3` | Readings per sensor when `humidity_averaging_enabled` is true (clamped to 1–10). Also the minimum burst for a `calibrate_humidity` or `calibrate_temperature` wake. |
| `sht41_humidity_offset_rh` / `bme280_humidity_offset_rh` | number | `0` | Manual humidity offset in %RH added to that sensor's reading (clamped to −20..20, result clamped to 0–100). Applied before the fused and delta columns. A `calibrate_humidity` wake folds learned corrections into these values. |
| `sht41_temperature_offset_c` / `bme280_temperature_offset_c` | number | `0` | Manual temperature offset in °C added to that sensor's reading (clamped to −10..10, result clamped to −50..130). Applied before the fused and delta columns. A `calibrate_temperature` wake folds learned corrections into these values. |
| `calibrate_temperature` | bool | `false` | One-shot temperature calibration, the twin of `calibrate_humidity`. Set it to `true` only while both sensors are right next to each other: the next wake samples each sensor independently (at least 3 times, temperature averaged over the burst), compares it with the inverse-variance fused temperature (weighted by each sensor's datasheet error, SHT41 ±0.2 °C, BME280 ±0.5 °C), saves the corrections into the two offset keys above, and clears this flag. Leave it `false` once the sensors are apart. If either sensor fails to read, the flag stays on and it retries next wake. |
| `calibrate_humidity` | bool | `false` | One-shot calibration. Set it to `true` only while both sensors are right next to each other: the next wake samples each sensor independently, compares it with the inverse-variance fused humidity (weighted by each sensor's datasheet error, SHT41 ±1.8 %RH, BME280 ±3 %RH), saves the corrections into the two offset keys above, and clears this flag. Leave it `false` once the sensors are apart — it never recalibrates on its own. If either sensor fails to read, the flag stays on and it retries next wake. |
| `include_deltas` | bool | `false` | Append `temperature_delta_c` and `humidity_delta_rh` (SHT41 minus BME280) after the sensor columns, independently of `sensor_columns`. Sentinel `-999.00` when either sensor failed. |
| `temperature_unit` | string | `"celsius"` | Temperature column unit and suffix: `"celsius"` (`*_temperature_c`) or `"fahrenheit"` (`*_temperature_f`; deltas scale by 9/5, no offset). Fusion is always computed in °C. Invalid values keep the previous setting. |
| `pressure_unit` | string | `"atm"` | Pressure column unit and suffix: `"hpa"`, `"kpa"`, `"atm"`, or `"pa"` (1 atm = 101325 Pa). Decimals follow the unit: atm 4, hPa/kPa 2, Pa integer. Invalid values keep the previous setting. |
| `sd_firmware_update` | bool | `true` | Apply SD firmware updates (see Building and flashing): a `firmware-<X.Y.Z>.bin` in the card root (highest version wins) or a legacy `firmware.bin`. `false` disables them; USB flashing is unaffected. |
| `min_battery_voltage` | number | `3.5` | Battery shutoff threshold in volts. Below this, the cycle is abandoned without writing anything (checked after mount, before `config.json` is loaded, and again under load before each data write); an unreadable ADC read also blocks writes. `0` disables the check. Out-of-range values are rejected and the previous/default value is kept (the pre-load battery guard uses the same rule). Sized for the XC6206 (assumed 3.3 V variant; package marking digit `3` + `K`): dropout is low (250 mV typ @ 100 mA for the 3.0 V type), so 3.5 V keeps the output above the ESP32-C3/SD 2.7 V floor even out of regulation. The ~200 mA guaranteed current limit is the tighter constraint -- ESP + SD bursts can exceed it at any input voltage, so measure the 3.3 V rail during writes if logs go missing at high voltage. If your variant is not 3.3 V, re-derive this from its datasheet dropout chart. |
| `wait_for_time_sync` | bool | `false` | When `true`, the device blocks at a serial time-set prompt on boot. Cleared automatically after a successful set or a `c` keypress. |
| `awake_hold_sec` | number | `5` | Seconds to stay awake (USB up) after each cycle before deep sleep — a programming window so flashing doesn't race a sub-second wake. Clamped to `0`–`3600`. |
| `sd_fail_hold_sec` | number | `10` | Seconds to stay awake (USB up) after the SD card fails to mount (3 attempts, 2 s apart) before deep sleep. This is the fallback flashing window when there is no card to read the config from, so the built-in default of 10 applies even before any config loads. Clamped to `0`–`3600`. |
| `log_level_serial` | string | `"info"` | Serial verbosity: `"none"`/`"error"`/`"warn"`/`"info"`/`"debug"`/`"verbose"`. |
| `log_level_file` | string | `"warn"` | On-card error-log verbosity, same values. Independent of `log_level_serial`: the serial level gates the console, this one gates the file (the global log level is the more verbose of the two). |
| `new_log_on_poweron` | bool | `true` | Mint a new log file on a true power-on only; deep-sleep timer wakes and simulated deep-sleep restarts append to the current file. `false` reuses the current file on every wake. Ignored when `custom_log_name` is non-blank. |
| `custom_log_name` | string | `""` (blank) | Optional log filename (basename only, e.g. `"birdhouse.csv"`). Blank = auto-generated names. Non-blank overrides everything: every wake appends to this one file. Path separators and FAT-illegal characters make it ignored. |
| `active_log_READ_ONLY` | string | *(firmware-managed)* | Basename of the current log file. **Read-only** — editing it by hand has no effect. |
| `debug_console` | bool | `false` | When `true`, after each sample the firmware blocks at an interactive serial debug console (`ls`/`tree`/`cat`/`info`/`config`/`time`) with the SD card still mounted and the load rail on, until `q` is typed. See [Debug console](#debug-console). |
| `status_led_indicators` | bool | `true` | Blink patterns on the onboard LED (GPIO 8) for special events, run while the load rail is on: 3 fast blinks = SD firmware update installed; 2 fast = new log file minted; 4 slow = RTC or a sensor failed to register; 6 fast = SD card would not mount; 2 long = battery shutoff / under-load skip; 1 long = data write failed; 3 slow = new firmware checked in after an update. `false` disables all patterns (the LED still stays lit while the SD-disable switch is on). Before `config.json` loads (no card) the default is on. |
| `simulated_deep_sleep` | bool | `false` | When `true`, instead of deep-sleeping, the firmware stays awake for `sample_interval_min` and then software-restarts, so the USB port stays up for flashing/monitoring. Debugging aid only (full power draw); not honoured before `config.json` loads (no card). |
| `error_log_max_bytes` | number | `65536` | Size cap for the `logs/errors_v<version>_<HARDWARE_ID>.log` file. At/above this size, the file is rotated to `<name>.1` (replacing any previous backup) and a fresh log starts. Clamped to `4096`–`1048576`. |

Built-in timezone names: `UTC`, `Etc/UTC`, `America/New_York`,
`America/Chicago`, `America/Denver`, `America/Los_Angeles`,
`America/Phoenix`, `Europe/London`, `Europe/Paris`, `Europe/Berlin`,
`Australia/Sydney`, `Asia/Tokyo`. Any other name that looks like a
POSIX TZ string (contains a digit, e.g. `EST5EDT,M3.2.0/2,M11.1.0/2`)
is passed through as-is.

Legacy keys from older builds are still honoured on load only:
`software_id` and `firmware_id` (both renamed to `card_id`) and `sample_interval_sec`
(converted to minutes). Saves always write the current names.

## Debug console

Set `"debug_console": true` in `config.json` and reset the board.
After the sample is written, the firmware blocks at a serial prompt
with the SD card still mounted and the load rail on, so you can
inspect the card over USB instead of removing it. Type `q` to quit
and return to the normal shutdown/deep-sleep path. It is read-only
and confined to `/sdcard` (relative paths are relative to `/sdcard`).

```
debug> tree
/sdcard
  - _Card_ID_BIRDHOUSE-01
  - _Firmware_v2.5.0
  - _MAC_10003BDCB594
  - config.json
  d data
    - BIRDHOUSE-01_v2.5.0_20261227_060726_ESP32C3-10003BDCB594.csv
    - analyze.py
  d logs
    - errors_v<version>_<HARDWARE_ID>.log
debug> cat config.json
debug> info
debug> time
debug> q
```

| Command | Meaning |
| :--- | :--- |
| `ls [path]` | List a directory (default `/sdcard`), sorted by name, with sizes and modification times. |
| `tree [path]` | Recursive listing (default `/sdcard`, max depth 4, 512 entries). |
| `cat <path>` | Print a file, first 64 KiB only. |
| `info` / `config` | Identity, active config values, wake cause, and SD state. |
| `time` | Current UTC and local RTC time. |
| `help` | Command list. |
| `q` | Quit and go to deep sleep. |

Note: the console blocks indefinitely until `q` (like the time-set
prompt). If it is left open, the device never sleeps — set
`debug_console` back to `false` when done, or just reset it.

`tools/debug.py` drives the console from the host: it polls for the
USB port, resets the board, waits for the console banner, and
presents a local menu forwarding `ls`/`tree`/`cat`/`info`/`config`/
`time`, plus `download <path> [dest]` (saves a file locally) and
`reset`. Batch mode runs commands non-interactively:

```sh
. ~/.espressif/tools/activate_idf_v6.1.1.sh
python3 tools/debug.py                            # interactive menu
python3 tools/debug.py --cmd "tree" --cmd "info"  # batch, then quit
```

There is no way for the script to switch `debug_console` on by
itself: the flag is read from `config.json` at boot, and no serial
command exists before the console opens. Set it in the config
first, then run the script.

## Analyzing logs

`tools/analyze.py` renders a terminal dashboard for the CSV logs
(stdlib only -- no numpy/matplotlib): summary statistics per metric,
a per-row SHT41-vs-BME280 comparison (the sensors may be in
different places, so they're compared rather than averaged away), data-quality counts (failed
`-999.00` reads, fallback timestamps, interval gaps), a sparkline
chart, hourly averages, and recent rows. It accepts one file or a
folder of `*.csv`, with `--from`/`--to` UTC filters, `--chart`,
`--hourly`, `--recent N`, and `--interactive` (view menu); run with
no argument in a terminal to pick files interactively.

```sh
python3 tools/analyze.py /path/to/data/
python3 tools/analyze.py log.csv --chart sht41_humidity_rh --hourly bme280_pressure_atm
```

The firmware embeds this script and writes a copy to
`/sdcard/data/analyze.py` on every data write (only when the content
changed), so it travels with the card -- download it with
`tools/debug.py` if you want to run it from the card itself.

## Setting the time

The DS3231 stores UTC, so the serial prompt takes **local** time and
converts it with the configured timezone's DST rules.

1. Unplug the board, set `"wait_for_time_sync": true` in
   `config.json`, and reinsert the card.
2. Plug the board in and open the USB monitor (`idf.py monitor`, or
   `python3 tools/set_time.py`). The prompt blocks until answered:

   ```
   [Time] UTC: 2026-12-26 19:53:46   Local: 2026-12-26 14:53:46 (EST5EDT,M3.2.0/2,M11.1.0/2)
   [Time] 't YYYY-MM-DD HH:MM:SS' (local) | 'q' skip (keep wait) | 'c' clear wait flag:
   ```

   - `t 2026-12-27 01:07:26` — set the RTC (local time); the firmware
     flips `wait_for_time_sync` back to `false` in `config.json`.
   - `q` — bypass for this boot only; the flag stays `true`, so the
     prompt returns next boot.
   - `c` — clear the flag without changing the time.
   - Bad input re-prompts instead of giving up.

`tools/set_time.py` automates this: it resets the board, waits for the
prompt, sends the host's current local time (or an explicit one), and
verifies the `RTC set:` confirmation. It requires
`"wait_for_time_sync": true` first, and needs pyserial (present in the
ESP-IDF venv):

```sh
. ~/.espressif/tools/activate_idf_v6.1.1.sh
python3 tools/set_time.py                      # host's current local time
python3 tools/set_time.py "2026-12-27 01:07:26"
python3 tools/set_time.py --port /dev/cu.usbmodem101
```

## Building and flashing

ESP-IDF **v6.1.1**, target `esp32c3`. `export.sh` / `idf.py` fail on
this machine (missing IDF Python venv), so build with ninja directly:

```sh
IDF_PATH=/Users/adam/.espressif/v6.1.1/esp-idf \
IDF_TOOLS_PATH=/Users/adam/.espressif/tools \
/Users/adam/.espressif/tools/ninja/1.12.1/ninja -C build
```

For a release, use `tools/birdhouse.py build --release`: it bumps
the patch version in `CMakeLists.txt` first (so the new number is
baked into the binary -- the SD updater skips images whose embedded
version matches the running one), builds, and copies the result to
`builds/firmware-<VERSION>.bin`. `--bump minor` / `--bump major`
choose a larger bump. Plain `build` changes no version and copies
nothing.

Because the device deep-sleeps between short wake cycles, the USB
port disappears most of the time — "no port" almost always means
"board is asleep", not "board is unplugged". Flash with
`tools/flash.sh`: it builds via ninja, then polls
`/dev/cu.usbmodem*` every 0.2 s and runs `esptool.py` on every
appearance, retrying until `--timeout` (default 180 s) expires.
(The earlier in-process `tools/flash.py` was deleted in 1.9.1: its
grab-the-port design still lost the race against the ~0.2 s wake
window.) For a generous window, set `"awake_hold_sec": 120` in
`config.json` and reset, or remove the SD card (`sd_fail_hold_sec`,
default 10 s, then applies).

### SD-card firmware updates (A/B, with rollback)

For field use, no USB needed. Copy a built app image to the
card root as `firmware-<X.Y.Z>.bin` — no renaming needed (e.g.
`cp build/birdhouse_climate_logger.bin firmware-2.6.0.bin` while
the card is in a reader). If several versioned files are
present, the highest version wins (compared numerically, so
`1.10.0` beats `1.9.0`). A legacy `firmware.bin` is used only
when no versioned file is present. On the next wake the device
flashes the image to the inactive OTA partition (`ota_0`/`ota_1`,
1700K each), points the bootloader at it, and leaves the source
file in place. The new firmware must check in by writing a data
row; if it never does, the bootloader boots the previous
partition instead of the bad one. The image may be a higher *or*
lower version than the running one. An image whose embedded
version matches the running one is skipped, so a left-behind
file is not re-flashed every wake. Updates are skipped while
`wait_for_time_sync` or the debug console is active, while a
previous update is still pending check-in, or when
`"sd_firmware_update": false` in `config.json` (default true).
Leave the card in for at least one full cycle after an update so
the check-in can happen. USB flashing via `tools/flash.sh`
(above) still works for development; it lands in `ota_0` and
marks it valid.

To watch the console across sleep/wake cycles, use
`tools/monitor.py` (same venv Python): it polls for the port,
prints while awake, and reopens on the next wake instead of dying
on the first disconnect.

Prefer `tools/birdhouse.py` as the entry point: it wraps all of
the above, tees every run (builds, flashes, monitors) to a
timestamped log in `logs/` and opens that log at start so the run
can be watched live. Use `--no-open` or `BIRDHOUSE_NO_OPEN=1` to
keep the editor closed (the log is still written).

## Versioning

Semantic versioning, single source of truth: `VERSION` in the top-level
`CMakeLists.txt` (currently `2.6.0`), surfaced at runtime via
`esp_app_desc()`.

- **MAJOR** — breaking change (e.g. log/config format)
- **MINOR** — new features
- **PATCH** — bug fixes only

## Project layout

```
├── CMakeLists.txt          # project + VERSION (firmware version)
├── partitions.csv          # A/B OTA partitions (ota_0 / ota_1)
├── sdkconfig.defaults      # USB Serial/JTAG as primary console, 4 MB flash, rollback
├── main/
│   ├── main.c              # wake cycle: rail -> SD/config -> RTC -> sensors -> log -> sleep
│   ├── hardware_config.h   # pin map, divider, timing constants
│   ├── config_manager.c/h  # config.json load/save, identity files, timezone table, log naming
│   ├── rtc_manager.c/h     # DS3231 driver (owns the I2C bus)
│   ├── sensor_manager.c/h  # SHT41 + BME280 drivers
│   ├── sd_card_manager.c/h # SD SPI mount, CSV burst writes
│   ├── power_management.c/h# load-rail GPIO + ADC battery reading
│   ├── ota_manager.c/h     # SD-card firmware updates, check-in and rollback
│   ├── event_log.c/h       # on-card error/warning log
│   └── debug_console.c/h   # serial debug console over USB
├── builds/                 # release images (firmware-<VERSION>.bin), gitignored except .gitkeep
└── tools/
    ├── birdhouse.py        # unified front-end: flash/build/monitor/debug/time/analyze/config/ports
    ├── set_time.py         # host script to set the RTC over USB
    ├── debug.py            # host script: interactive SD debug console over USB
    ├── analyze.py          # terminal dashboard for CSV logs (also embedded on-card)
    ├── flash.sh            # build + poll for the port and flash (poll + esptool.py)
    └── monitor.py          # sleep-aware serial monitor (reopens on each wake)
```

## Troubleshooting

- **Board boots into download mode / nothing runs with sensors plugged
  in** — I2C must be on GPIO 1/3, never 8/9 (strapping pins sampled at
  reset). Check the wiring, not the firmware.
- **`wait_for_time_sync` prompt never appears** — the flag must be
  `true` in `config.json`, and the board must have an SD card present
  (config is loaded after the SD mount). Also confirm the console is
  USB Serial/JTAG, not UART0.
- **Sensor fields are `-999.00`** — that sensor failed that cycle
  (NACK/CRC/timeout). The log line still records the other sensor.
  Check power to the switched rail and I2C wiring.
- **Files on the card show 1980-01-01** — the system clock is only
  synced from the RTC after RTC init; if the RTC itself is at its
  factory default, set the time via the serial prompt.
- **Can't flash** — the board is probably deep-asleep. Set
  `awake_hold_sec` on the card, then poll for the USB port and use
  direct `esptool` (see above).
- **SHT41 first attempt fails, second succeeds** — this happens
  sometimes; the driver retries up to 3 times, so it's harmless.

## Notes on the hardware quirks

- The SD-card holder and sensor modules have pull-ups (and the DS3231
  module, pull-downs) that can back-feed the switched rail through
  ESD diodes. The firmware disables internal pull-ups and drops rail
  pins to high-Z when the rail is off; external 2.2 kΩ pull-ups go to
  the switched rail. The eFuses are one-time-programmable — the
  "tripping" observed during development was download-mode entry and
  phantom power, not fuse damage.
- BME280 vs BMP280: a genuine BME280's lid reads `UP` (second-line
  first character `U`) and has a vent hole on the left; BMP280 lids
  use other codes (e.g. `KN`). The firmware checks chip ID `0x60`
  (BME280) vs `0x58` (BMP280).
