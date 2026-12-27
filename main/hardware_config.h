#ifndef HARDWARE_CONFIG_H
#define HARDWARE_CONFIG_H

/* --- GPIO Pin Mapping --- */

// ADC1 (High Quality)
#define GPIO_BATTERY_MONITOR_PIN    0

// SPI (SD Card - Native Hardware SPI)
#define GPIO_SD_MOSI_PIN            2
#define GPIO_SD_SCK_PIN             6
#define GPIO_SD_MISO_PIN            7
#define GPIO_SD_CS_PIN              10

// Power Management (Load Rail)
#define GPIO_LOAD_RAIL_PIN          5

// I2C Bus (SHT41, BME280, DS3231)
// NOTE: deliberately NOT GPIO 8/9. GPIO 2/8/9 are ESP32-C3 strapping
// pins sampled at reset (before app_main() runs) to select boot mode.
// The DS3231 module's passive 14k pull-downs to GND hold SDA/SCL low
// while the load rail is off, so boot:0x0 (USB_BOOT / download mode)
// and the app never starts -- regardless of internal pull-up settings.
// GPIO 1 and 3 are free, non-strapping ADC1 pins. Rewire SDA->GPIO1,
// SCL->GPIO3. The 14k pull-downs then only affect I2C high-level
// voltage (see rtc_manager.c), not boot.
#define GPIO_I2C_SCL_PIN            3
#define GPIO_I2C_SDA_PIN            1

/* Legacy I2C SDA (GPIO 9), now unused: power_rail_safe_state()
 * still drops it to high-Z in case a stray wire to the old wiring
 * is left in place. GPIO 8 is the Super Mini's onboard LED. */
#define GPIO_LEGACY_I2C_SDA_PIN     9

// SD-write disable switch (active HIGH, internal pull-down)
// Connect this pin to 3.3 V to disable ALL SD-card writes
// (data, config, error log, analyze.py). Leave it open (or
// unconnected) to enable logging. The internal pull-down means
// the open state draws ~0 current and defaults to enabled.
#define GPIO_SD_DISABLE_PIN         4

// Onboard LED (Super Mini, ACTIVE-LOW: low = on, high = off) --
// lit while the SD-write disable switch is on. Driven directly
// by the ESP32, not the load rail, so it works with the card
// unpowered/removed.
#define GPIO_STATUS_LED_PIN         8

/* --- Sensor Configuration --- */

// Battery Monitor Voltage Divider
// R1 (Top) = 100k, R2 (Bottom) = 68k
#define BATTERY_DIVIDER_RATIO       ((100.0f + 68.0f) / 68.0f)

/* --- Timing & Delay --- */

#define LOAD_RAIL_STABILIZATION_MS  100
#define DEEP_SLEEP_DURATION_MIN    1.0f // Default sample interval in minutes (fallback if config.json is missing/invalid)

/* Serial time-set prompt: after RTC init, before data capture, the
 * device shows the current UTC/local time and waits -- with no
 * timeout -- for one of: 't YYYY-MM-DD HH:MM:SS' (interpreted as
 * LOCAL time in the config timezone, stored in the RTC as UTC),
 * 'q' to bypass this boot only (wait_for_time_sync stays true), or
 * 'c' to clear wait_for_time_sync without setting the time. Bad
 * input re-prompts instead of giving up. The prompt only blocks
 * when config.json has "wait_for_time_sync": true, so it is safe
 * to keep enabled with real deep sleep. The flag is cleared only
 * by a timestamp set or by 'c'. Set to 0 to disable entirely. */
#define SERIAL_TIME_PROMPT_ENABLED 1

#endif // HARDWARE_CONFIG_H
