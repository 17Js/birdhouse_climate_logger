#include "event_log.h"
#include "config_manager.h"
#include "esp_log.h"
#include "esp_log_write.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>

static const char *TAG = "EVENT_LOG";

static esp_log_level_t s_file_level = ESP_LOG_WARN;
static char s_path[160];
static bool s_active = false;
static vprintf_like_t s_prev_vprintf = NULL;
static bool s_in_file_write = false; /* re-entrancy guard */

/* Pre-init ring buffer: config_load() can warn (unknown timezone,
 * clamped interval, ...) before the SD card is usable for the
 * error file. Keep the last few such lines and flush on init. */
#define PENDING_MAX 8
static char s_pending[PENDING_MAX][1024];
static int s_pending_count = 0;
static int s_pending_next = 0;

static bool level_passes_file(esp_log_level_t lvl) {
    return lvl != ESP_LOG_NONE && s_file_level != ESP_LOG_NONE && lvl <= s_file_level;
}

/* Formatted ESP_LOG lines start with the level letter ("E (123) ...").
 * Map it back to a level; anything unrecognised is treated as INFO. */
static esp_log_level_t level_from_line(const char *line) {
    switch (line[0]) {
        case 'E': return ESP_LOG_ERROR;
        case 'W': return ESP_LOG_WARN;
        case 'D': return ESP_LOG_DEBUG;
        case 'V': return ESP_LOG_VERBOSE;
        default:  return ESP_LOG_INFO;
    }
}

static void write_line(const char *line) {
    if (s_in_file_write || !s_active) return;
    s_in_file_write = true;
    FILE *f = fopen(s_path, "a");
    if (f != NULL) {
        fputs(line, f);
        if (line[0] == '\0' || line[strlen(line) - 1] != '\n') fputc('\n', f);
        fflush(f);
        fclose(f);
    }
    s_in_file_write = false;
}

static int event_log_vprintf(const char *format, va_list args) {
    int ret = s_prev_vprintf ? s_prev_vprintf(format, args) : vprintf(format, args);
    if (s_in_file_write || format == NULL) return ret;
    char line[1024];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(line, sizeof(line), format, copy);
    va_end(copy);
    if (!level_passes_file(level_from_line(line))) return ret;
    if (s_active) {
        write_line(line);
    } else if (s_pending_count < PENDING_MAX) {
        snprintf(s_pending[s_pending_count++], sizeof(s_pending[0]), "%s", line);
    } else {
        snprintf(s_pending[s_pending_next], sizeof(s_pending[0]), "%s", line);
        s_pending_next = (s_pending_next + 1) % PENDING_MAX;
    }
    return ret;
}

void event_log_set_file_level(esp_log_level_t level) {
    s_file_level = level;
}

esp_log_level_t event_log_file_level(void) {
    return s_file_level;
}

esp_err_t event_log_init(void) {
    if (s_active) return ESP_OK;
    if (mkdir("/sdcard/logs/errors", 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "Could not create /sdcard/logs/errors (errno %d); error log disabled",
                 errno);
        return ESP_FAIL;
    }
    time_t now = time(NULL);
    struct tm tm_now;
    char stamp[32] = "unknown";
    if (now > 946684800 && gmtime_r(&now, &tm_now) != NULL) { /* > 2000-01-01 */
        strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", &tm_now);
    }
    snprintf(s_path, sizeof(s_path), "/sdcard/logs/errors/error_%s_%s.txt",
             stamp, config_hardware_id());
    /* Touch the file so an empty-but-present file proves the hook ran. */
    FILE *f = fopen(s_path, "a");
    if (f == NULL) {
        ESP_LOGW(TAG, "Could not open %s; error log disabled", s_path);
        return ESP_FAIL;
    }
    fprintf(f, "# Birdhouse Climate Logger error log\n"
               "# Firmware %s, HID %s, file level %d\n",
            config_firmware_version(), config_hardware_id(), (int)s_file_level);
    fflush(f);
    fclose(f);

    s_prev_vprintf = esp_log_set_vprintf(event_log_vprintf);
    s_active = true;
    /* Flush anything buffered before the SD card was ready. */
    for (int i = 0; i < s_pending_count; i++) write_line(s_pending[i]);
    s_pending_count = 0;
    ESP_LOGI(TAG, "Error log: %s (file level %d)", s_path, (int)s_file_level);
    return ESP_OK;
}

const char *event_log_path(void) {
    return s_path;
}
