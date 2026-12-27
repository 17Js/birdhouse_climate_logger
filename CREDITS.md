# Credits

## Human authorship and direction

This project was designed, specified, and hardware-verified by its
human author. All hardware decisions (pin mapping, power-rail
protocol, sensor and SD-card wiring), configuration values, and
testing — including flashing the board, reading sensor output, and
debugging boot/pull-up/efuse issues on real hardware — were done by
the human, who reviewed and approved the changes before they were
committed.

## AI assistance

The firmware code, documentation, and helper scripts in this
repository were written with AI assistance using an AI coding agent
running in **LM Studio Bionic** on the author's local machine
(LM Link / local inference, not a cloud service).

- **Models used for this project** (all run locally via LM Studio
  Bionic):
  - `meta/muse-glimmer-1.5` (display name: **Muse Glimmer 1.5**) —
    by far the majority of the work, and the model Bionic reports for
    the current development session. Reasoning level: medium.
  - `qwen/qwen3.8-27b` (**Qwen3.8 27B**) — used for some parts.
  - `lmstudio-community/Qwen3-Coder-30B-A3B-Instruct` (**Qwen3
    Coder 30B A3B Instruct**) — used for some parts.
  - `google/gemma-4-26b-a4b-qat` (**Gemma 4 26B A4B QAT**) — used
    for some parts.

  The human author confirmed the model list above; the Glimmer 1.5
  identifier was additionally verified from Bionic's session
  metadata, not self-reported by the model.
- The agent generated, edited, built, and flashed firmware, and
  drafted documentation. It did not have independent access to the
  hardware: every hardware claim in this repository (pin behaviour,
  sensor readings, deep-sleep timing, SD-card contents) was
  confirmed by the human author observing the physical board.

## Transparency notes

- If the session model is ever changed, this file should be
  updated to record it.
- AI-generated code was reviewed against the ESP-IDF v6.1.1 headers
  and the sensor datasheets (DS3231, SHT41, BME280) during
  development, and is provided as-is in a pre-pre-alpha project.
  It has not been independently audited for safety-critical use.

## Third-party components

- **ESP-IDF v6.1.1** (Espressif) — framework, drivers, and build
  system. See the ESP-IDF licence in the ESP-IDF distribution.
- **Bosch BME280** datasheet and SensorAPI compensation formulas
  (Bosch Sensortec) — used for register definitions and integer
  pressure/humidity compensation.
- **Sensirion SHT41** datasheet — measurement command and CRC-8
  polynomial.
- **Maxim/Analog Devices DS3231** datasheet — register layout and
  BCD time format.
- **Python / pyserial** — `tools/set_time.py` only.
