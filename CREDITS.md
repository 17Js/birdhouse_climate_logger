# Credits

## The human part

The project was designed and tested by its author: the hardware
choices, the wiring, the configuration values, and every check
against the real board (flashing it, reading sensor output,
working through boot and pull-up problems) were done by hand.
The code and documentation below were drafted with AI help and
then reviewed and approved before being committed.

## AI assistance

The firmware, helper scripts, and docs in this repository were
written with an AI coding agent running locally in LM Studio
Bionic (not a cloud service). The models used were:

- **Muse Glimmer 1.5** (`meta/muse-glimmer-1.5`) — most of the work.
- **Qwen3.8 27B** (`qwen/qwen3.8-27b`)
- **Qwen3 Coder 30B A3B Instruct** (`lmstudio-community/Qwen3-Coder-30B-A3B-Instruct`)
- **Gemma 4 26B A4B QAT** (`google/gemma-4-26b-a4b-qat`)

The agent could build and flash the firmware, but it had no
independent access to the hardware — every claim about pins,
sensor readings, timings, and SD-card contents was confirmed by
the author watching the physical board. If the session model
changes, this list should be updated.

The code was checked against the ESP-IDF v6.1.1 headers and the
DS3231, SHT41, and BME280 datasheets as it went. It's an
early-stage project and is provided as-is.

## Third-party components

- **ESP-IDF v6.1.1** (Espressif) — framework, drivers, build system.
- **Bosch BME280** datasheet and SensorAPI compensation formulas
  (Bosch Sensortec) — register definitions and integer
  pressure/humidity compensation.
- **Sensirion SHT41** datasheet — measurement command and CRC-8
  polynomial.
- **Maxim/Analog Devices DS3231** datasheet — register layout and
  BCD time format.
- **Python / pyserial** — the host tools in `tools/`.
