# Birdhouse Climate Logger

A low-power environmental logger for an **ESP32-C3 (Super Mini)**. It wakes
from deep sleep, powers a MOSFET-gated sensor/SD-card rail, takes a burst of
readings, appends one row to a CSV on a microSD card, and sleeps again.

If you can't already tell, this codebase has been 99% AI generated.
I'm pretty sure this is the only line of text here that _hasn't_
been written by an LLM.

> **AI disclosure:** This project was developed with AI assistance
> (LM Studio Bionic, primarily `meta/muse-glimmer-1.5`, also
> Qwen3.8, Qwen3 Coder, and Gemma 4 — see
> [CREDITS.md](CREDITS.md) for details). Hardware design, wiring,
> and verification were done by the human author.
>
> **Status: pre-pre-alpha.** Hardware-verified for a single sample cycle
> (SHT41, BME280, DS3231, SD card), but the project is still being
> developed and the on-card format may change without notice. There is
> only one SD card in use during development; expect it to be reformatted.

## Features

- **Sensors (I2C, kept separate — never merged):**
  - SHT41 — temperature + relative humidity (address `0x44`)
  - BME280 — temperature, humidity, and pressure (probes `0x76`, then `0x77`; chip ID `0x60`)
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
  file per power-on and a separate `logs/errors/` error log.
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
| 10 | SPI CS (SD card) | Native hardware SPI |
| 8, 9 | *Unused* | Legacy I2C pins; left high-Z. Do not use for I2C — GPIO 2/8/9 are strapping pins sampled at reset, before firmware runs. |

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
├── _Firmware_v1.4.0          extensionless identity files (see below)
├── _MAC_10003BDCB594
├── _Card_ID_HOMEKITCHEN-01
├── config.json
└── logs/
    ├── HOMEKITCHEN-01_v1.4.0_20261227_060726_ESP32C3-10003BDCB594.csv  (one per power-on)
    └── errors/               error/warning log (one per power-on)
```

### Identity files (SD root)

Written only when missing or changed, so they don't wear the card:

| File | Content |
| :--- | :--- |
| `_Firmware_v<X.Y.Z>` | The firmware version (from the top-level `CMakeLists.txt`) |
| `_MAC_<12 hex digits>` | The chip's MAC address. **Previous** `_MAC_*` files are preserved, as a record of every device that has used the card. |
| `_Card_ID_<firmware_id>` | The `firmware_id` from `config.json` |

Stale `_`-prefixed files from a previous firmware ID or
version are deleted, except preserved `_MAC_*` files. The leading `_`
makes them sort before `config.json` and `logs/`.

### Log files

A **new log file on every power-on** (deep-sleep timer wakes append to the current one), under `logs/`:

```
<FIRMWARE_ID>_v<version>_YYYYMMDD_HHMMSS_<HARDWARE_ID>.csv
```

`YYYYMMDD_HHMMSS` is the **UTC timestamp of the entry**, so files
never collide across power-ons on the same day. The current name is
recorded in `config.json` as `active_log_READ_ONLY` — **read-only**,
editing it has no effect. With `"new_log_on_poweron": false` the
current file is reused on every wake (until the firmware ID,
version, or hardware ID changes). A non-blank `"custom_log_name"`
overrides all of this: every wake appends to that one file. A
timestamp that cannot be parsed goes to
`logs/nodate_<HARDWARE_ID>.csv`.

### Error log

Separate from the data CSVs, in `logs/errors/`, one file per
power-on: `error_YYYYMMDD_HHMMSS_<HARDWARE_ID>.txt`. It contains
only errors and important warnings (the `log_level_file` verbosity
level, default `"warn"`) — routine lifecycle chatter stays on
serial only. Events before the SD card is ready are buffered in RAM
and flushed when the file opens; events with no SD card are dropped
from the file (serial still shows them).

### Log format

A header row, then one row per wake:

```
timestamp_utc,timestamp_local,sht41_temperature_c,sht41_humidity_rh,bme280_temperature_c,bme280_humidity_rh,bme280_pressure_hpa,battery_voltage,timestamp_fallback
2026-12-27 06:07:26,2026-12-27 01:07:26,22.74,43.15,22.61,36.43,1004.51,4.51,0
```

| Column | Unit | Notes |
| :--- | :--- | :--- |
| `timestamp_utc` | `YYYY-MM-DD HH:MM:SS` | From the DS3231, always UTC |
| `timestamp_local` | `YYYY-MM-DD HH:MM:SS` | Same instant, in the configured timezone (DST-aware) |
| `sht41_temperature_c` / `sht41_humidity_rh` | °C / %RH | |
| `bme280_temperature_c` / `bme280_humidity_rh` / `bme280_pressure_hpa` | °C / %RH / hPa | |
| `battery_voltage` | V | At the divider input |
| `timestamp_fallback` | 0 / 1 | `1` when the RTC could not be read and both timestamps are the `1970-01-01 00:00:00` fallback |

All numeric fields use two decimal places. Any failed measurement
(sensor or battery) is the shared sentinel `-999.00`.

## Configuration

`/sdcard/config.json` — hand-editable JSON. The firmware rewrites it
atomically (temp file + rename) when it changes a flag or the active
log. Invalid or missing fields fall back to defaults.

```json
{
  "firmware_id": "HOMEKITCHEN-01",
  "sample_interval_min": 0.25,
  "timezone": "America/New_York",
  "wait_for_time_sync": false,
  "awake_hold_sec": 5,
  "sd_fail_hold_sec": 10,
  "log_level_serial": "info",
  "log_level_file": "warn",
  "new_log_on_poweron": true,
  "custom_log_name": "",
  "active_log_READ_ONLY": "HOMEKITCHEN-01_v1.4.0_20261227_060726_ESP32C3-10003BDCB594.csv"
}
```

| Key | Type | Default | Meaning |
| :--- | :--- | :--- | :--- |
| `firmware_id` | string | `BIRDHOUSE-01` | Card/installation ID. Used in the `_Card_ID_*` file and log filenames. No `/ \ : * ? " < > \|`, control characters, or leading/trailing whitespace; max 31 chars. Changing it starts a new log file on the next wake (one is minted every wake anyway). |
| `sample_interval_min` | number | `1.0` | Minutes between samples; fractional values allowed (`0.5` = 30 s). Clamped to `0.05`–`1440`. |
| `timezone` | string | `America/New_York` | IANA-style name from the built-in table (below) or a raw POSIX TZ string. Unknown names fall back to UTC. |
| `wait_for_time_sync` | bool | `false` | When `true`, the device blocks at a serial time-set prompt on boot. Cleared automatically after a successful set or a `c` keypress. |
| `awake_hold_sec` | number | `5` | Seconds to stay awake (USB up) after each cycle before deep sleep — a programming window so flashing doesn't race a sub-second wake. Clamped to `0`–`3600`. |
| `sd_fail_hold_sec` | number | `10` | Seconds to stay awake (USB up) after the SD card fails to mount (3 attempts, 2 s apart) before deep sleep. This is the fallback flashing window when there is no card to read the config from, so the built-in default of 10 applies even before any config loads. Clamped to `0`–`3600`. |
| `log_level_serial` | string | `"info"` | Serial verbosity: `"none"`/`"error"`/`"warn"`/`"info"`/`"debug"`/`"verbose"`. |
| `log_level_file` | string | `"warn"` | On-card error-log verbosity, same values. Cannot record levels above `log_level_serial`. |
| `new_log_on_poweron` | bool | `true` | Mint a new log file on power-on (any non-timer wake, incl. reset); deep-sleep timer wakes append to the current file. `false` reuses the current file on every wake. Ignored when `custom_log_name` is non-blank. |
| `custom_log_name` | string | `""` (blank) | Optional log filename (basename only, e.g. `"birdhouse.csv"`). Blank = auto-generated names. Non-blank overrides everything: every wake appends to this one file. Path separators and FAT-illegal characters make it ignored. |
| `active_log_READ_ONLY` | string | *(firmware-managed)* | Basename of the current log file. **Read-only** — editing it by hand has no effect. |

Built-in timezone names: `UTC`, `Etc/UTC`, `America/New_York`,
`America/Chicago`, `America/Denver`, `America/Los_Angeles`,
`America/Phoenix`, `Europe/London`, `Europe/Paris`, `Europe/Berlin`,
`Australia/Sydney`, `Asia/Tokyo`. Any other name that looks like a
POSIX TZ string (contains a digit, e.g. `EST5EDT,M3.2.0/2,M11.1.0/2`)
is passed through as-is.

Legacy keys from older builds are still honoured on load only:
`software_id` (renamed to `firmware_id`) and `sample_interval_sec`
(converted to minutes). Saves always write the current names.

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

ESP-IDF **v6.1.1**, target `esp32c3`. The `export.sh` script fails on
this machine (missing Python env); activate with:

```sh
. ~/.espressif/tools/activate_idf_v6.1.1.sh
idf.py set-target esp32c3
idf.py build
idf.py flash
```

Because the device deep-sleeps between short wake cycles, `idf.py flash`
can lose the race against the wake window. Direct `esptool` from
`build/` (after setting `awake_hold_sec` to a few seconds) is more
reliable — poll for the `/dev/cu.usbmodem*` port and flash the instant
it appears:

```sh
cd build
python -m esptool --chip esp32c3 -p /dev/cu.usbmodem101 -b 460800 \
  --before default-reset --after hard-reset write-flash "@flash_args"
```

The USB port disappears during deep sleep; monitoring must poll/reopen
the port continuously rather than assuming a persistent connection.

## Versioning

Semantic versioning, single source of truth: `VERSION` in the top-level
`CMakeLists.txt` (currently `1.3.0`), surfaced at runtime via
`esp_app_desc()`.

- **MAJOR** — breaking change (e.g. log/config format)
- **MINOR** — new features
- **PATCH** — bug fixes only

## Project layout

```
├── CMakeLists.txt          # project + VERSION (firmware version)
├── sdkconfig.defaults      # USB Serial/JTAG as primary console
├── main/
│   ├── main.c              # lifecycle: rail -> SD/config -> RTC -> prompt -> sensors -> log -> deep sleep
│   ├── hardware_config.h   # pin map, divider, timing constants
│   ├── config_manager.c/h  # config.json load/save, identity files, timezone table, log naming
│   ├── rtc_manager.c/h     # DS3231 driver (owns the I2C bus)
│   ├── sensor_manager.c/h  # SHT41 + BME280 drivers
│   ├── sd_card_manager.c/h # SD SPI mount, CSV burst writes
│   └── power_management.c/h# load-rail GPIO + ADC battery reading
└── tools/
    └── set_time.py         # host script to set the RTC over USB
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
- **SHT41 first attempt fails, second succeeds** — known behaviour;
  the driver retries up to 3 times. Not an error to worry about.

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
