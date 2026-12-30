#ifndef CONFIG_MANAGER_H
#define CONFIG_MANAGER_H

#include "esp_err.h"
#include <stdint.h>
#include <stddef.h>

#define CONFIG_PATH          "/sdcard/config.json"
#define DEFAULT_FIRMWARE_ID  "BIRDHOUSE-01"
#define DEFAULT_TIMEZONE     "America/New_York"
#define FIRMWARE_ID_MAX_LEN  31
#define TIMEZONE_MAX_LEN     63
#define ACTIVE_LOG_MAX_LEN   127

typedef struct {
    char firmware_id[FIRMWARE_ID_MAX_LEN + 1];
    /* Minutes between samples (fractional, e.g. 0.5 = every 30 s),
     * from "sample_interval_min" in config.json. Clamped to
     * 0.05..1440 minutes on load. */
    double sample_interval_min;
    /* Timezone name as written in config.json: an IANA-style name
     * ("America/New_York") resolved via a built-in table, or a raw
     * POSIX TZ string ("EST5EDT,M3.2.0/2,M11.1.0/2"). Local time and
     * DST are derived from this; the DS3231 itself always stores
     * UTC. Unknown names fall back to UTC. */
    char timezone[TIMEZONE_MAX_LEN + 1];
    /* Basename of the currently active log file (informational
     * only). Written as "active_log_READ_ONLY" in config.json:
     * editing it by hand does nothing -- the firmware mints or
     * reuses files according to new_log_on_poweron / custom_log_name.
     * Format (auto-generated): "FID_v<version>_YYYYMMDD_HHMMSS_HID.csv". */
    char active_log_read_only[ACTIVE_LOG_MAX_LEN + 1];
    /* When true (default), a brand-new log file is minted on every
     * power-on (any non-timer wake, incl. reset) and deep-sleep
     * timer wakes append to the existing file. When false, the
     * current file is always reused until the firmware ID,
     * version, or hardware ID changes. Ignored when
     * custom_log_name is non-blank. */
    bool new_log_on_poweron;
    /* Optional user-chosen log filename (basename only, e.g.
     * "birdhouse.csv"). Blank (default) = auto-generated names.
     * Non-blank overrides everything: every wake appends to this
     * one file, regardless of timestamps, IDs, or power-on state.
     * Must not contain path separators or FAT-illegal characters. */
    char custom_log_name[ACTIVE_LOG_MAX_LEN + 1];
    /* Serial (USB console) verbosity: "none"/"error"/"warn"/
     * "info"/"debug"/"verbose". Default "info". Applied by
     * config_apply_log_levels() after config_load(). */
    char log_level_serial[16];
    /* On-card error-log verbosity (see event_log.c): same values.
     * Default "warn" -- errors and important warnings only. The
     * file cannot record levels above the serial level. */
    char log_level_file[16];
    /* When true, the serial time-set prompt blocks at boot until a
     * time is entered (or 'q' to skip). A successful set clears this
     * flag and persists the change, so later boots skip the prompt.
     * Set it true in config.json to request a resync. Default false. */
    bool wait_for_time_sync;
    /* Seconds to stay awake (USB port up) after each cycle, before
     * entering deep sleep. Default 5 = a short programming window
     * even on a freshly erased card (set 0 to sleep immediately).
     * Set it to e.g. 120 in config.json, then reset the board, to
     * get a programming window without racing the 15 s wake cycle.
     * Clamped to 0..3600 on load. */
    uint32_t awake_hold_sec;
    /* Seconds to stay awake (USB port up) after the SD card fails
     * to mount, before deep sleep. This is the fallback flashing
     * window when no card is present (config cannot be read then),
     * so it defaults to 10 even before any config is loaded.
     * Clamped to 0..3600 on load. */
    uint32_t sd_fail_hold_sec;
    /* When true (default false), after each sample the firmware
     * blocks at an interactive serial debug console (ls/tree/cat/
     * info/config/time) with the SD card still mounted and the
     * load rail on, until 'q' is entered; then it shuts down as
     * usual. Debugging aid only: it never sleeps until you quit. */
    bool debug_console;
    /* When true, shutdown_and_sleep() pretends to deep-sleep:
     * it waits out sample_interval_min awake (USB port up) and
     * then software-resets, instead of calling
     * esp_deep_sleep_start(). For flashing and debugging
     * without racing the wake window. Default false. Not
     * honoured before config_load() (e.g. with no card), where
     * the built-in real deep sleep still applies. */
    bool simulated_deep_sleep;
    /* Which timestamp column(s) the data log carries: "both"
     * (default) writes timestamp_utc and timestamp_local, "utc"
     * writes only timestamp_utc, "local" writes only
     * timestamp_local. The first line of each new log file notes
     * the basis (and the timezone when local is involved). */
    char timestamp_mode[16];
    /* Which temperature/humidity columns the data log carries:
     * "both" (default) writes the SHT41 and BME280 columns as-is,
     * "sht41" / "bme280" write only that sensor, and "fused"
     * writes a single temperature_c / humidity_rh pair -- the
     * inverse-variance weighted mean of the two sensors by their
     * datasheet typical accuracies (see sensor_manager.h).
     * Pressure is BME280-only, so it is written whenever BME280
     * or "fused" is selected, and omitted for "sht41".
     * Fusion assumes both sensors see the same air. */
    char sensor_columns[16];
    /* When true, append temperature_delta_c and
     * humidity_delta_rh (SHT41 minus BME280) after the sensor
     * columns, independently of sensor_columns. Default false. */
    bool include_deltas;
    /* Display units for the logged temperature and pressure
     * columns. Internally everything stays canonical (deg C and
     * Pa); conversion happens only when writing a CSV row, so
     * fusion and deltas are always computed in deg C. The unit
     * is also baked into the column suffix (e.g. *_temperature_f,
     * bme280_pressure_atm) and the header comment, so files
     * written under different settings stay self-describing.
     * temperature_unit: "celsius" (default) or "fahrenheit".
     * pressure_unit: "hpa" / "kpa" / "atm" / "pa" (default
     * "atm"). Invalid values keep the previous setting. */
    char temperature_unit[16];
    char pressure_unit[16];
    /* When true (default), an SD firmware image present at wake
     * is flashed to the inactive OTA partition and booted on the
     * next wake, regardless of whether its version is higher or
     * lower than the running one. The source file is left in
     * place; an image whose embedded version matches the
     * running one is skipped, so a left-behind file is not
     * re-flashed. Candidates are `firmware-<X.Y.Z>.bin` files in
     * the card root (the highest version wins if several are
     * present), falling back to a legacy `firmware.bin`. Never
     * applied while wait_for_time_sync or debug_console is
     * active, or while a freshly installed firmware is still
     * pending check-in. Set false to stop SD updates (USB
     * flashing via tools/flash.sh is unaffected). */
    bool sd_firmware_update;
    /* Battery shutoff threshold in volts (config key
     * "min_battery_voltage"). If the measured battery voltage is
     * below this, the cycle is abandoned before the SD card is
     * mounted or written at all (and re-checked just before each
     * data write), so a sagging regulator cannot corrupt the card.
     * Default 3.5; 0 disables the check. Clamped to 0..4.2 on load.
     * 3.5 is sized for the XC6206 regulator (assumed 3.3 V variant;
     * marking digit 3 + 'K' on the package). Its dropout is low
     * (250 mV typ @ 100 mA for the 3.0 V type, less for higher
     * output types), so at 3.5 V in the output stays above the
     * ESP32-C3 / SD card 2.7 V floor even out of regulation. The
     * tighter constraint is current, not voltage: the XC6206
     * guarantees only ~200 mA, which ESP + SD bursts can exceed
     * at any input voltage -- measure the 3.3 V rail during
     * writes if logs go missing at high battery voltage. If your
     * variant is not 3.3 V, re-derive this threshold from its
     * dropout (datasheet electrical-characteristics chart). */
    float min_battery_voltage;
    /* Size cap for the /sdcard/logs/errors_v<version>_<HID>.log file. When
     * appending would exceed it, the old file is rotated to
     * "<name>.1" (replacing any previous backup) and a fresh
     * log starts. Default 65536 bytes. Clamped to 4096..1048576. */
    uint32_t error_log_max_bytes;
} app_config_t;

/* Loads /sdcard/config.json into memory. If the file is missing,
 * writes a default config and uses it. A corrupt or invalid file
 * falls back to firmware defaults for the bad fields instead of
 * failing. Must be called after the SD card is mounted. Applies
 * the loaded timezone via config_apply_timezone(). */
esp_err_t config_load(void);

/* Persists the in-memory config to CONFIG_PATH (via a temp file +
 * rename, so a power cut cannot leave a half-written JSON file). */
esp_err_t config_save(void);

const app_config_t *config_get(void);

/* Resolves config.timezone to a POSIX TZ string and installs it
 * with setenv("TZ", ...) + tzset(), so localtime_r() (and mktime()
 * for serial time entry) apply the correct offset and DST rules. */
void config_apply_timezone(void);

/* The resolved POSIX TZ string for the current config. */
const char *config_timezone_posix(void);

/* Unique, factory-burned identity of this chip, derived from its
 * base MAC via esp_read_mac(): "ESP32C3-XXXXXXXXXXXX" (uppercase hex,
 * no separators -- colons are illegal in FAT filenames). */
const char *config_hardware_id(void);

/* Firmware version, single source of truth: the VERSION in the
 * top-level CMakeLists.txt, via esp_app_desc(). */
const char *config_firmware_version(void);

/* Writes the three extensionless identity files in the SD root:
 * "_Firmware_v<version>", "_MAC_<12 hex digits>", and
 * "_Card_ID_<firmware ID>" -- only if missing or their content
 * differs, and deletes any other "_"-prefixed
 * files in the SD root, so stale files from a previous firmware
 * ID or firmware version do not linger. Previous "_MAC_" files
 * are preserved as a record of every device that has used the
 * card. Contents are the bare value plus a newline. Must be
 * called after config_load(). */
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

/* Battery shutoff threshold in volts (config.min_battery_voltage;
 * default 3.5, 0 = disabled). Before config_load() the struct is
 * zero-initialised, so fall back to the default 3.5 then. */
float config_min_battery_voltage(void);

/* Pre-load peek at "min_battery_voltage" in CONFIG_PATH for the
 * battery shutoff guard, which runs before the SD card is mounted
 * and before config_load(). Returns 3.5 (the default) if the
 * card/file/key is missing or invalid. No side effects. */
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

/* Sets wait_for_time_sync and persists the config. Returns the
 * config_save() result; on failure the flag is still updated in
 * RAM but will revert from config.json on the next boot. */
esp_err_t config_set_wait_for_time_sync(bool wait);

/* Applies log_level_serial / log_level_file: sets the global
 * esp_log level to max(serial, file) (the ESP_LOG macros gate on
 * this before the event-log hook runs) and configures the file
 * filter. Safe to call before event_log_init(). */
void config_apply_log_levels(void);

/* Resolves the full path of the log file for an entry whose UTC
 * timestamp is `utc_timestamp` ("YYYY-MM-DD HH:MM:SS") and whether
 * this wake was a power-on (non-timer wake) or a deep-sleep timer
 * wake. Auto-generated names look like
 * "FID_v<version>_YYYYMMDD_HHMMSS_HID.csv" under /sdcard/data/.
 * Behaviour: a non-blank custom_log_name wins outright (append to
 * /sdcard/data/<custom_log_name>). Otherwise, if
 * new_log_on_poweron is true and `is_power_on` is set (non-timer
 * wake), mint a new timestamped file; otherwise reuse
 * active_log_read_only if it still matches the current firmware
 * ID, version, and hardware ID, minting a new one if it does not.
 * The minted name is recorded in active_log_READ_ONLY and persisted
 * best-effort. An unusable timestamp yields
 * /sdcard/data/nodate_<HID>.csv. */
esp_err_t config_resolve_active_log(const char *utc_timestamp, bool is_power_on,
                                    char *out_path, size_t out_size);

/* Whether the interactive serial debug console opens after each
 * sample (config.debug_console). */
bool config_debug_console(void);

/* Whether shutdown_and_sleep() should simulate deep sleep
 * (config.simulated_deep_sleep; default false). */
bool config_simulated_deep_sleep(void);

/* Whether a new log file is minted on power-on (config.new_log_on_poweron). */
bool config_new_log_on_poweron(void);

#endif // CONFIG_MANAGER_H
