# Project notes

This file is the running record of what has been done, what is
known to work, and the quirks to remember. The detailed behaviour
lives in `README.md`; the version history in `CHANGELOG.md`.

## Where things stand (2026-12-31)

The firmware is at **2.1.0**, committed, pushed, and tested on the
real board. In short:

- **2.0.0** added firmware updates from the SD card. Put a
  `firmware-<version>.bin` file in the card root and the device
  installs it on a later wake, then checks in by writing a data
  row. If the new version never checks in, the bootloader falls
  back to the previous one. USB flashing still works as before.
- **2.1.0** added `simulated_deep_sleep` (stay awake for one
  sample interval instead of deep-sleeping, handy for flashing
  and debugging) and versioned SD files: if several
  `firmware-<version>.bin` files are on the card, the newest is
  used, the file is left alone, and a file matching the running
  version is skipped.
- `tools/birdhouse.py` is the one command to run for building,
  flashing, monitoring, setting the time, and analysing logs.
  It writes a log for every run and opens it so the run can be
  watched.

The board was last left running 2.1.0, with simulated deep sleep
turned on in its `config.json`. The only firmware image kept
locally is `builds/firmware-2.1.0.bin` (also the GitHub release
asset); monitor captures live in `logs/`. Both folders are
gitignored except for their `.gitkeep` files.

## Building, flashing, watching

- **Build** with ninja directly (`idf.py` and `export.sh` don't
  work on this machine — the IDF Python venv is missing):

  ```sh
  IDF_PATH=/Users/adam/.espressif/v6.1.1/esp-idf \
  IDF_TOOLS_PATH=/Users/adam/.espressif/tools \
  /Users/adam/.espressif/tools/ninja/1.12.1/ninja -C build
  ```

  Through the front end, `python3 tools/birdhouse.py build`.
- **Flash** with `python3 tools/birdhouse.py flash` (or
  `tools/flash.sh`). It builds first, then polls for the USB
  port and flashes the moment it appears, retrying until the
  timeout (default 180 s). The port only exists while the board
  is awake, so a missing port usually means "asleep", not
  "unplugged". For a long window, take the SD card out (the
  board then stays up for `sd_fail_hold_sec`, default 10 s) or
  set `awake_hold_sec` to 120 and reset. Flashing lands in
  `ota_0` and marks it valid, whatever the rollback state.
- **Watch** with `python3 tools/birdhouse.py monitor`. It keeps
  reconnecting as the board sleeps and wakes, and passes typed
  input through to the board.

## Things that look like bugs but aren't

- **Battery voltage reads ~0.01 V on USB power.** The divider
  is fed from the battery, not the USB rail. With the divider
  wired for testing between 3.3 V and ground it reads about
  1.7 V at the pin (about 4.2 V reported). The
  `min_battery_voltage` shutoff therefore correctly stops all
  cycles on USB power unless the threshold is set to 0.
- **"SD mount failure" in a monitor log** often just means the
  card was taken out deliberately to get a flashing window.
- **SHT41 first attempt failing, second succeeding** is normal;
  the driver retries up to 3 times.
- **A flash test with a short `--timeout` may still flash** if
  the port happens to be up. That's how the same 2.1.0 image
  got flashed once during testing — harmless, but worth
  noticing.
- **GPIO 8 (status LED) polarity was questioned once.** The
  author asked to leave it alone; it hasn't been revisited.

## Testing visibility

When builds, flashes, or other tests are run, they go through
`tools/birdhouse.py` so each run is saved as
`logs/birdhouse-<timestamp>-<command>.log` and opened at the
start, and the report afterwards names the log file(s) and the
key lines. The log is the record to re-check if something looks
wrong. (Standalone `tools/flash.sh` does the same on its own.)

## Preferences and ground rules

- Say **firmware**, not "software".
- Semver: major = breaking change, minor = new feature,
  patch = bug fix only.
- Don't commit, push, or flash unless asked. When asked, do
  exactly that step and no more.
- "Suggest only" means talk through the idea, don't implement.
- Keep the AI crediting as it is: `CREDITS.md` and the README
  name Muse Glimmer 1.5 (most of the work) plus Qwen3.8,
  Qwen3 Coder, and Gemma 4.
- The GPIO 4 switch parks the board awake with the LED lit so
  the card can be swapped safely. The full pin map and cycle
  description are in `README.md`.
- The regulator is an XC6206 (assumed 3.3 V variant). The
  `min_battery_voltage` default of 3.5 V was worked out from
  its dropout; don't go back to the old "needs 3.6–3.8 V"
  advice.
