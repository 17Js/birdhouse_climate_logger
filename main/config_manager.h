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
    /* Basename of the currently active log file (e.g.
     * "HOMEKITCHEN-01_v1.2.0_20261227_ESP32C3-A1B2....csv"), or "" if no
     * log has started yet. Persisted in config.json so the same
     * file is reused across reboots/deep sleep until the firmware
     * ID or version changes.
     * The date is the UTC date of the first entry, YYYYMMDD. */
    char active_log[ACTIVE_LOG_MAX_LEN + 1];
    /* When true, the serial time-set prompt blocks at boot until a
     * time is entered (or 'q' to skip). A successful set clears this
     * flag and persists the change, so later boots skip the prompt.
     * Set it true in config.json to request a resync. Default false. */
    bool wait_for_time_sync;
    /* Seconds to stay awake (USB port up) after each cycle, before
     * entering deep sleep. Default 0 = sleep immediately. Set it to
     * e.g. 120 in config.json, then reset the board, to get a
     * programming window without racing the 15 s wake cycle.
     * Clamped to 0..3600 on load. */
    uint32_t awake_hold_sec;
    /* Programming/debug freeze: after the load rail is switched on
     * (LED lit) and config.json is loaded, block forever -- USB port
     * up, rail on -- until the board is reset. No sensors are read
     * and nothing is logged. Set true, reset the board, flash, then
     * set it back to false. Default false. */
    bool freeze_after_rail_on;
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
 * "Card_ID_<firmware ID>" -- only if missing or their content
 * differs, and deletes any other "_"- or "Card_ID_"-prefixed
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

/* Freeze after the load rail is on (config.freeze_after_rail_on). */
bool config_freeze_after_rail_on(void);

/* Current value of wait_for_time_sync. */
bool config_wait_for_time_sync(void);

/* Sets wait_for_time_sync and persists the config. Returns the
 * config_save() result; on failure the flag is still updated in
 * RAM but will revert from config.json on the next boot. */
esp_err_t config_set_wait_for_time_sync(bool wait);

/* Resolves the full path of the log file to append to for an entry
 * whose UTC timestamp is `utc_timestamp` ("YYYY-MM-DD HH:MM:SS").
 * Reuses config.active_log if it still matches the current firmware
 * ID, firmware version, and hardware ID (which embeds the MAC);
 * otherwise mints "FID_v<version>_YYYYMMDD_HID.csv" from
 * the UTC date, persists it as active_log, and returns its path
 * under /sdcard/logs/. An unusable timestamp yields
 * /sdcard/logs/nodate.csv and is NOT persisted. */
esp_err_t config_resolve_active_log(const char *utc_timestamp,
                                    char *out_path, size_t out_size);

#endif // CONFIG_MANAGER_H
