#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>

#define CONFIG_PATH          "/sdcard/config.json"
#define DEFAULT_CARD_ID       "BIRDHOUSE-01"
#define DEFAULT_TIMEZONE     "America/New_York"
#define CARD_ID_MAX_LEN       31
#define TIMEZONE_MAX_LEN     63
#define ACTIVE_LOG_MAX_LEN   127

typedef struct {
    char card_id[CARD_ID_MAX_LEN + 1];
    /* Minutes between samples, fractional (0.5 = every 30 s).
     * Clamped to 0.05..1440 on load. */
    double sample_interval_min;
    /* IANA-style name ("America/New_York") or raw POSIX TZ string.
     * Unknown names fall back to UTC. The DS3231 always stores UTC. */
    char timezone[TIMEZONE_MAX_LEN + 1];
    /* Current log file basename, informational only. Editing it in
     * config.json does nothing; see config_resolve_active_log(). */
    char active_log_read_only[ACTIVE_LOG_MAX_LEN + 1];
    /* New log file on every power-on (default true); every other
     * wake (deep-sleep timer wakes and simulated deep-sleep
     * restarts) appends to the current file. Ignored when
     * custom_log_name is set. */
    bool new_log_on_poweron;
    /* Optional fixed log filename (basename only). Blank means
     * auto-generated names. */
    char custom_log_name[ACTIVE_LOG_MAX_LEN + 1];
    /* Serial verbosity: none/error/warn/info/debug/verbose. */
    char log_level_serial[16];
    /* On-card error-log verbosity. Cannot exceed the serial level. */
    char log_level_file[16];
    /* Show the serial time-set prompt at boot (default false).
     * A successful set clears this flag. */
    bool wait_for_time_sync;
    /* Seconds awake after each cycle before deep sleep (default 5).
     * Clamped to 0..3600. */
    uint32_t awake_hold_sec;
    /* Seconds awake after an SD mount failure (default 10, used
     * even before any config is loaded). Clamped to 0..3600. */
    uint32_t sd_fail_hold_sec;
    /* Open the serial debug console after each sample instead of
     * sleeping, until 'q' is entered (default false). */
    bool debug_console;
    /* Blink patterns on the onboard LED (GPIO 8) for special
     * events: firmware update installed, new log file, peripheral
     * registration failure, SD mount failure, battery shutoff,
     * data write failure, and update check-in (default true).
     * Before config_load() (no card) indicators default to on. */
    bool status_led_indicators;
    /* Stay awake for sample_interval_min and restart, instead of
     * deep-sleeping (default false). Not honoured before
     * config_load(). */
    bool simulated_deep_sleep;
    /* Timestamp columns: "both", "utc", or "local" (default both). */
    char timestamp_mode[16];
    /* Sensor columns: "both", "sht41", "bme280", or "fused"
     * (one weighted average pair; see sensor_manager.h). Pressure
     * is BME280-only. */
    char sensor_columns[16];
    /* Append SHT41-minus-BME280 delta columns (default false). */
    bool include_deltas;
    /* Humidity calibration: take humidity_average_samples
     * readings per sensor per wake and average them (default
     * off, i.e. one reading, as before). Temperature and
     * pressure still come from a single reading. */
    bool humidity_averaging_enabled;
    /* Samples to average when humidity_averaging_enabled is on
     * (default 3, clamped to 1..10). */
    uint32_t humidity_average_samples;
    /* Manual humidity offsets in %RH, added to each sensor's
     * reading (default 0, clamped to -20..20). Applied before
     * fusion and deltas, so those use the calibrated values;
     * the result is clamped to 0..100. */
    float sht41_humidity_offset_rh;
    float bme280_humidity_offset_rh;
    /* One-shot humidity calibration (default false). Set it
     * to true only when both sensors are temporarily in the
     * same air: the next wake samples each sensor
     * independently (at least 3 times), folds each sensor's
     * error against the inverse-variance fused humidity into
     * its manual offset, saves config.json, and clears this
     * flag -- so calibration never runs again until it is
     * set again. Leave it false in normal use, especially
     * when the sensors are in different places. */
    bool calibrate_humidity;
    /* Manual temperature offsets in deg C, added to each sensor's
     * reading (default 0, clamped to -10..10). Applied before
     * fusion and deltas; the result is clamped to -50..130. */
    float sht41_temperature_offset_c;
    float bme280_temperature_offset_c;
    /* One-shot temperature calibration (default false). Same
     * contract as calibrate_humidity, but for temperature:
     * set it to true only when both sensors are temporarily
     * in the same air; the next wake samples each sensor
     * independently (at least 3 times), folds each sensor's
     * error against the inverse-variance fused temperature
     * into its manual offset, saves config.json, and clears
     * this flag. */
    bool calibrate_temperature;
    /* Logged units (celsius/fahrenheit; hpa/kpa/atm/pa). Values
     * are stored in deg C and Pa and converted only when writing
     * a CSV row; the unit is also part of the column name. */
    char temperature_unit[16];
    char pressure_unit[16];
    /* Install SD firmware updates (default true). Higher or lower
     * versions are both accepted; the source file is left in
     * place. See ota_manager.h for the rules. */
    bool sd_firmware_update;
    /* Battery shutoff threshold in volts (default 3.5; 0 disables).
     * Below it, the cycle is abandoned before any SD write. 3.5 V
     * is chosen for the XC6206 regulator -- see README. */
    float min_battery_voltage;
    /* Error-log size cap in bytes (default 65536). Clamped to
     * 4096..1048576; the old file is rotated to "<name>.1". */
    uint32_t error_log_max_bytes;
} app_config_t;

/* Load /sdcard/config.json. Missing file: write defaults and use
 * them. Bad fields fall back to defaults. Call after mounting
 * the SD card. */
esp_err_t config_load(void);

/* Save the in-memory config (temp file + rename, so a power cut
 * cannot leave a half-written file). */
esp_err_t config_save(void);

const app_config_t *config_get(void);

/* Install config.timezone as the system TZ, so localtime_r()
 * applies the right offset and DST rules. */
void config_apply_timezone(void);

/* The resolved POSIX TZ string for the current config. */
const char *config_timezone_posix(void);

/* This chip's identity: "ESP32C3-" plus its MAC in uppercase hex.
 * No separators, since colons are illegal in FAT filenames. */
const char *config_hardware_id(void);

/* Firmware version, from CMakeLists.txt via esp_app_desc(). */
const char *config_firmware_version(void);

/* Write the _Firmware_*, _MAC_*, and _Card_ID_* identity files
 * in the SD root, if missing or changed. Stale "_" files from
 * an old firmware ID or version are removed; old _MAC_ files are
 * kept. Call after config_load(). */
esp_err_t config_ensure_identity_files(void);

/* Sample interval in minutes (config.sample_interval_min). */
double config_sample_interval_min(void);

/* Seconds to hold awake after each cycle (config.awake_hold_sec). */
uint32_t config_awake_hold_sec(void);

/* Seconds to hold awake after an SD mount failure
 * (config.sd_fail_hold_sec; default 10, used even if the config
 * itself could not be loaded because there is no card). */
uint32_t config_sd_fail_hold_sec(void);

/* Size cap (bytes) for the /sdcard/logs/errors_v<version>_<HID>.log file (default 65536,
 * used even before config_load()). */
uint32_t config_error_log_max_bytes(void);

/* Battery shutoff threshold in volts (default 3.5; 0 = off).
 * Falls back to 3.5 before config_load(). */
float config_min_battery_voltage(void);

/* Read min_battery_voltage straight from config.json, for the
 * guard that runs before config_load(). Returns 3.5 if the
 * card, file, or key is missing or invalid. */
float config_peek_min_battery_voltage(void);

/* Timestamp column selection: "both", "utc", or "local"
 * (config.timestamp_mode; default "both"). */
const char *config_timestamp_mode(void);

/* Sensor column selection: "both", "sht41", "bme280", or
 * "fused" (config.sensor_columns; default "both"). */
const char *config_sensor_columns(void);

/* Whether to append SHT41-minus-BME280 delta columns
 * (config.include_deltas; default false). */
bool config_include_deltas(void);

/* Whether humidity readings are averaged over several samples
 * (config.humidity_averaging_enabled; default false). */
bool config_humidity_averaging_enabled(void);

/* Samples averaged per sensor when averaging is on
 * (config.humidity_average_samples; default 3). */
uint32_t config_humidity_average_samples(void);

/* Manual humidity offsets in %RH (defaults 0). */
float config_sht41_humidity_offset_rh(void);
float config_bme280_humidity_offset_rh(void);

/* Whether one-shot humidity calibration is pending
 * (config.calibrate_humidity; default false). */
bool config_calibrate_humidity(void);

/* Record a one-shot humidity calibration: fold each sensor's
 * correction (%RH, relative to the fused reference) into its
 * manual offset, clear calibrate_humidity, and save the
 * config. On save failure the in-memory config is restored
 * and the error is returned, so the calibration retries on
 * a later wake. */
esp_err_t config_record_humidity_calibration(float sht41_delta_rh, float bme280_delta_rh);

/* Manual temperature offsets in deg C (defaults 0). */
float config_sht41_temperature_offset_c(void);
float config_bme280_temperature_offset_c(void);

/* Whether one-shot temperature calibration is pending
 * (config.calibrate_temperature; default false). */
bool config_calibrate_temperature(void);

/* Record a one-shot temperature calibration: fold each sensor's
 * correction (deg C, relative to the fused reference) into its
 * manual offset, clear calibrate_temperature, and save the
 * config. On save failure the in-memory config is restored
 * and the error is returned, so the calibration retries on
 * a later wake. */
esp_err_t config_record_temperature_calibration(float sht41_delta_c, float bme280_delta_c);

/* Logged temperature unit: "celsius" (default) or "fahrenheit"
 * (config.temperature_unit). */
const char *config_temperature_unit(void);

/* Logged pressure unit: "hpa" / "kpa" / "atm" / "pa"
 * (config.pressure_unit; default "atm"). */
const char *config_pressure_unit(void);

/* Whether SD firmware updates (firmware-<X.Y.Z>.bin /
 * legacy firmware.bin) are enabled
 * (config.sd_firmware_update; default true). */
bool config_sd_firmware_update(void);

/* Current value of wait_for_time_sync. */
bool config_wait_for_time_sync(void);

/* Set wait_for_time_sync and save the config. On save failure
 * the new value stays in RAM only and reverts next boot. */
esp_err_t config_set_wait_for_time_sync(bool wait);

/* Apply the serial and file log levels. Safe before
 * event_log_init(). */
void config_apply_log_levels(void);

/* Work out the log file path for this wake. custom_log_name wins
 * outright. Otherwise a power-on mints a new timestamped file
 * (if new_log_on_poweron); a timer wake reuses the current file
 * if it still matches this firmware ID, version, and chip. An
 * unusable timestamp goes to data/nodate_<HID>.csv. */
esp_err_t config_resolve_active_log(const char *utc_timestamp, bool is_power_on,
                                    char *out_path, size_t out_size);

/* Whether the interactive serial debug console opens after each
 * sample (config.debug_console). */
bool config_debug_console(void);

/* Whether the onboard LED (GPIO 8) should run blink patterns for
 * special events (config.status_led_indicators; default true,
 * and on before config_load() when no card is present). */
bool config_status_led_indicators(void);

/* Whether shutdown_and_sleep() should simulate deep sleep
 * (config.simulated_deep_sleep; default false). */
bool config_simulated_deep_sleep(void);

/* Whether a new log file is minted on power-on (config.new_log_on_poweron). */
bool config_new_log_on_poweron(void);

#endif // CONFIG_MANAGER_H
