# Prototype wiring

A wiring plan for the current firmware (2.5.0), written as tables
instead of a drawn schematic. Everything in the first sections is
taken from the code (`main/hardware_config.h`, `main/power_management.c`,
`main/rtc_manager.c`, `main/sensor_manager.c`, `main/sd_card_manager.c`)
and must not change. The last sections are suggestions for parts and
values the firmware doesn't care about.

Two rails run through the whole design:

- **3V3** — always on. Feeds the ESP32-C3, the SD card, and all three
  I2C devices. Their power supply never turns off.
- **SW_GND** — the switched ground. The SD card and all three I2C
  devices connect their GND pin here, not to plain GND. SW_GND is
  tied to GND only while the load-rail switch (section 3) is on:
  about 1.6 seconds per wake. With SW_GND floating, the loads have
  no return path and draw no current.

## 1. Power

| Item | Connection |
|---|---|
| Battery | 3 × AA in series, about 4.5 V nominal (up to 4.8 V fresh) |
| Regulator | See the decision below — pick **one** of the two options |
| 3V3 rail | Always on; feeds the ESP32-C3, the SD card, all three I2C devices, the SD-disable switch, and the status LED |

**Pick one power path.** Don't feed both the regulator and VIN:

1. **Simplest (recommended).** Battery straight into the Super Mini's
   VIN pin, and take the 3V3 rail from the module's 3V3 pin. No
   separate regulator needed. The battery-life estimate assumes about
   82.5% regulator efficiency, which is roughly what the module's
   onboard regulator gives, so the numbers hold either way.
2. **Separate regulator.** Battery into a 3.3 V LDO (e.g. ME6213-3.3
   or AMS1117-3.3), and feed the LDO output into the module's 3V3 pin.
   This bypasses the module's own regulator, which works on most
   Super Mini revisions but is worth checking on yours before you
   rely on it. If you go this way, put 10 µF and 100 nF capacitors
   across the LDO's output.

Either way, the battery monitor (section 4) taps the battery *before*
the regulator, so it sees the real pack voltage.

## 2. The ESP32-C3 Super Mini

| GPIO | Signal | Goes to |
|---|---|---|
| 0 | Battery monitor (ADC) | Divider node in section 4 |
| 1 | I2C SDA | SHT41, BME280, DS3231 |
| 2 | SPI MOSI | SD card CMD |
| 3 | I2C SCL | SHT41, BME280, DS3231 |
| 4 | SD-write disable | Switch in section 5 |
| 5 | Load-rail gate | 2N7002 in section 3 |
| 6 | SPI SCK | SD card CLK |
| 7 | SPI MISO | SD card D0 |
| 8 | Status LED | Onboard LED (already fitted, active-low) |
| 9 | — | **Do not use.** Strapping pin; see the note below |
| 10 | SPI CS | SD card CS |
| VIN | Power in | See section 1 |
| USB-C | Console / programming | Computer |

Two things about this board that the firmware depends on:

- **GPIO 2, 8 and 9 are strapping pins**, sampled at reset before any
  firmware runs. I2C must stay on GPIO 1 and 3. The DS3231 module
  has passive 14 kΩ pull-downs on its SDA/SCL lines, so if I2C were
  on GPIO 8 or 9 those pull-downs would hold the boot mode at
  USB download mode and the app would never start.
- **Wakeup is a timer only.** There is no external wake signal to
  wire; the ESP32-C3 deep-sleeps for the sample interval and wakes
  itself.

## 3. Load-rail switch (GPIO 5 → SW_GND)

The switch is a **2N7002, an N-channel MOSFET**. It can't switch the
3.3 V rail from the top — the gate would need to go above the rail
to turn it on — so it switches the **ground** of the SD card and the
three I2C devices instead:

| Part | Connections |
|---|---|
| Q1, 2N7002 | Drain → SW_GND; source → GND; gate → GPIO 5 |
| 100 kΩ resistor | Gate to GND (pull-down, so the rail stays off while GPIO 5 is floating at reset) |

How it works: GPIO 5 high → Q1 conducts → SW_GND is tied to GND and
the loads have a return path. GPIO 5 low → Q1 off → SW_GND floats
and the loads draw no current, even though their 3.3 V supply is
still live. The firmware waits 100 ms after turning the rail on
before touching any of the devices, and when it turns the rail off
it also drops all the SPI and I2C pins to high impedance, so the
loads' pull-ups can't back-feed current through the ESP into the
dead side.

The 2N7002 is well within spec for this: gate threshold max 2.5 V
(3.3 V drive is fine), continuous drain current 170–300 mA depending
on vendor (the rail averages ~53 mA), and a few ohms on-resistance
at 3.3 V gate, so expect a small drop on SW_GND at peak SD current —
harmless for these devices. **Pinout: SOT-23 is 1 = gate, 2 = source,
3 = drain — check your package, TO-92 ordering differs.**

One consequence worth noting: because the loads' VCC is always on,
the I2C and SD pull-ups in sections 6 and 7 go to **3V3**, not to a
switched rail. The README describes pull-ups to a switched rail,
which would need a P-channel switch this design doesn't use; the
firmware's high-impedance shutdown is what prevents back-feed here.

## 4. Battery monitor

| Part | Connection |
|---|---|
| R1, 100 kΩ | Battery (+) to the VBAT_ADC node |
| R2, 68 kΩ | VBAT_ADC node to GND |
| VBAT_ADC | To GPIO 0 |
| 100 nF capacitor (optional) | VBAT_ADC node to GND |

The divider ratio is 168/68 = 2.47, so a 4.5 V pack reads about
1.82 V at GPIO 0. The ADC runs at 12 bits with the 12 dB attenuation,
whose full scale is about 3.1 V — comfortably above anything a
3 × AA pack will produce, and the firmware line-fits calibrates the
conversion when the chip allows it.

## 5. SD-disable switch and status LED

| Item | Connection |
|---|---|
| SPST switch | GPIO 4 to 3V3. Open = logging on; closed = SD writes suppressed |
| Status LED | Onboard Super Mini LED on GPIO 8, active-low (GPIO 8 low = lit) |

GPIO 4 has an internal pull-down, so leaving the switch open draws
essentially no current and logging stays on. Closing it parks the
device awake with the rail off and the LED lit, until the switch is
opened again. This is the safe way to pull or swap the card: the
firmware checks GPIO 4 before it ever turns the rail on.

If you fit an external LED instead of using the onboard one, wire the
anode to 3V3 through 330 Ω and the cathode to GPIO 8.

## 6. I2C bus (100 kHz)

| Device | Address | VCC | GND | Notes |
|---|---|---|---|---|
| SHT41 | 0x44 | 3V3 | SW_GND | Temperature + humidity |
| BME280 | 0x76 (0x77 on some modules) | 3V3 | SW_GND | Temperature, humidity, pressure |
| DS3231 RTC | 0x68 | 3V3 | SW_GND | Real-time clock |

All three share SDA (GPIO 1) and SCL (GPIO 3), with 2.2 kΩ pull-up
resistors from SDA and SCL to **3V3** (the always-on rail). Their
VCC is always on, so the pull-ups are too — only their ground is
switched.

Two device details:

- **BME280:** tie CSB to 3V3 to put the chip in I2C mode. SDO and
  CSB go nowhere near the ESP32-C3. Some breakouts have a solder
  jumper for this instead of a wire.
- **DS3231:** fit the CR2032 on the VBAT pin. That's what keeps the
  clock running while SW_GND is floating; without it every wake
  starts from the factory default time. The module's LED (if fitted)
  goes from 3V3 through about 220 Ω to SW_GND, so it lights only
  while the rail is on. Many modules already have this fitted — only
  add it if yours doesn't.

## 7. SD card (SPI)

| ESP32-C3 | SD module |
|---|---|
| GPIO 2 (MOSI) | CMD |
| GPIO 6 (SCK) | CLK |
| GPIO 7 (MISO) | D0 |
| GPIO 10 (CS) | CS |
| 3V3 | VCC |
| SW_GND | GND |

D1–D3, CD and WP are left unconnected. Optional: 10 kΩ pull-ups on
CLK, CMD and D0 to 3V3 — many SD modules already have them, so
check before adding. The card needs to be FAT-formatted, and the
firmware only mounts it after the rail is on.

## 8. Bring-up order

1. **Power only.** Check 3.3 V at the module, and that SW_GND has
   no continuity to GND while the board is off.
2. **Rail switch.** On reset, GPIO 5 should go high for about 1.6 s
   and SW_GND should tie to GND with it, then float again when the
   cycle finishes.
3. **I2C.** All three devices should answer at 100 kHz. If the board
   won't boot at all, suspect SDA/SCL on a strapping pin before
   anything else.
4. **SD card last.** FAT-formatted, SPI mode, mounted only after the
   rail is on.

If you change a pin in `main/hardware_config.h`, this document needs
updating to match — the code is the source of truth.
