#ifndef EVENT_LOG_H
#define EVENT_LOG_H

#include "esp_err.h"
#include "esp_log_level.h"

/* On-card error/warning log, separate from the data CSV.
 *
 * One file per firmware version and chip: errors_v<version>_<HID>.log
 * in /sdcard/logs/. It's created on the first qualifying event
 * (a clean boot leaves no empty file), and rotated to "<name>.1"
 * when it reaches error_log_max_bytes, so it can't grow forever.
 * Only warnings and errors are written, not routine chatter.
 *
 * event_log_init() hooks ESP's logging to forward lines to the
 * file while keeping serial output. Events before init are kept
 * in a small RAM buffer and written once the card is ready; events
 * with no card are dropped (serial still shows them). */

void event_log_set_file_level(esp_log_level_t level);
esp_log_level_t event_log_file_level(void);

/* Install the log hook and flush buffered events. Call after
 * mounting the SD card and loading the config. Creates no file
 * itself. If the logs directory can't be created, logging
 * continues on serial only. */
esp_err_t event_log_init(void);

/* Current error-file path. */
const char *event_log_path(void);

#endif // EVENT_LOG_H
