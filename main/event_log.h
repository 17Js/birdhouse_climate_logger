#ifndef EVENT_LOG_H
#define EVENT_LOG_H

#include "esp_err.h"
#include "esp_log_level.h"

/* On-card error/warning log, separate from the data CSV.
 *
 * One file per firmware version + hardware ID, errors_v<version>_<HID>.log in /sdcard/logs/
 * -- not one per power-on. It is created lazily on the first
 * qualifying event (a clean boot leaves no empty file behind),
 * appended to thereafter, and each entry is prefixed with a
 * wall-clock timestamp (local time per the config timezone, or
 * uptime before the system clock is synced from the RTC). When
 * the file reaches config.error_log_max_bytes (default 65536) it
 * is rotated to errors.log.1 (replacing any previous backup) and
 * a fresh log starts, so it cannot grow without bound. Only
 * events at or above the configured file level (default "warn")
 * are written -- errors and important warnings, not routine
 * lifecycle chatter.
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

/* Install the log hook and flush any pre-init buffered events.
 * Must be called after sd_card_init() and config_load(). No file
 * is created by this call. No-op (returns ESP_ERR_INVALID_STATE)
 * if already initialised. Returns ESP_FAIL if the logs directory
 * cannot be created; logging continues on serial only. */
esp_err_t event_log_init(void);

/* Current error-file path. */
const char *event_log_path(void);

#endif // EVENT_LOG_H
