#ifndef EVENT_LOG_H
#define EVENT_LOG_H

#include "esp_err.h"
#include "esp_log_level.h"

/* On-card error/warning log, separate from the data CSV.
 *
 * Logs live in /sdcard/logs/errors/, one file per power-on, named
 * "error_YYYYMMDD_HHMMSS_<HID>.txt" from the system clock (synced
 * from the DS3231 before event_log_init() is called). Only events at
 * or above the configured file level (default "warn") are written --
 * errors and important warnings, not routine lifecycle chatter.
 *
 * Implementation: event_log_init() installs an esp_log_set_vprintf()
 * hook that forwards the already-formatted ESP_LOG* line to the file
 * (serial output is preserved by chaining to the previous handler).
 * Events emitted before init (e.g. an unknown timezone during
 * config_load()) are kept in a small RAM ring buffer and flushed
 * when init succeeds. Events emitted while the SD card is not
 * mounted are dropped; they remain visible on serial.
 *
 * Note: ESP_LOG macros gate on the runtime serial level before
 * calling the hook, so the file can never record a level higher
 * than the serial level. config_apply_log_levels() therefore sets
 * the global level to max(serial, file) and lets the file filter
 * do the rest. */

void event_log_set_file_level(esp_log_level_t level);
esp_log_level_t event_log_file_level(void);

/* Open this power-on's error file and install the log hook.
 * Must be called after sd_card_init(), config_load() and a
 * ds3231_sync_system_time() (so the filename timestamp is real).
 * No-op (returns ESP_ERR_INVALID_STATE) if already initialised.
 * Returns ESP_FAIL if the file cannot be opened; logging continues
 * on serial only. */
esp_err_t event_log_init(void);

/* Current error-file path ("" if not initialised). */
const char *event_log_path(void);

#endif // EVENT_LOG_H
