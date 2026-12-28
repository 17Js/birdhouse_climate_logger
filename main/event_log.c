#include "event_log.h"
#include "config_manager.h"
#include "esp_log.h"
#include "esp_log_write.h"
#include "esp_timer.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <errno.h>
#include <time.h>

static const char *TAG = "EVENT_LOG";

/* One file per firmware version + hardware (MAC-derived) ID, in
 * /sdcard/logs/. Created lazily on the first qualifying event
 * (never an empty file), appended to thereafter, and rotated to
 * <path>.1 when it reaches config.error_log_max_bytes. Naming the
 * file by version/HID means a new firmware or a different board
 * starts a fresh error log instead of appending to a stale one
 * whose header names the old version. */
static esp_log_level_t s_file_level = ESP_LOG_WARN;
static char s_path[160]; /* set by event_log_init() */
static bool s_active = false;
static vprintf_like_t s_prev_vprintf = NULL;
static bool s_in_file_write = false; /* re-entrancy guard */

/* Pre-init ring buffer: config_load() can warn (unknown timezone,
 * clamped interval, ...) before the SD card is usable for the
 * error file. Keep the last few such lines and flush on init. */
#define PENDING_MAX 8
static char s_pending[PENDING_MAX][1200];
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

/* Prefix a line with a wall-clock timestamp so entries can be
 * correlated with the data CSVs (the ESP_LOG "(123)" is only
 * uptime). Local time per the config timezone; before the system
 * clock is synced from the RTC, fall back to uptime. */
static void stamp_line(const char *line, char *out, size_t out_size) {
    time_t now = time(NULL);
    struct tm tm_now;
    if (now > 946684800 && localtime_r(&now, &tm_now) != NULL) {
        char ts[32];
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_now);
        snprintf(out, out_size, "[%s] %s", ts, line);
    } else {
        snprintf(out, out_size, "[uptime %lld ms] %s",
                 (long long)(esp_timer_get_time() / 1000), line);
    }
}

static void write_header(FILE *f) {
    fprintf(f, "# Birdhouse Climate Logger error log\n"
               "# Firmware %s, HID %s, file level %d\n",
            config_firmware_version(), config_hardware_id(), (int)s_file_level);
}

static void rotate_if_needed(void) {
    struct stat st;
    if (stat(s_path, &st) != 0) return; /* No file yet: nothing to rotate */
    if ((uint32_t)st.st_size < config_error_log_max_bytes()) return;
    /* Single backup only: the previous .1 is discarded. */
    char backup[168];
    snprintf(backup, sizeof(backup), "%s.1", s_path);
    remove(backup);
    if (rename(s_path, backup) != 0) {
        ESP_LOGW(TAG, "Could not rotate %s (errno %d); appending anyway",
                 s_path, errno);
    }
}

static void write_line(const char *line) {
    if (s_in_file_write || !s_active) return;
    s_in_file_write = true;
    rotate_if_needed();
    struct stat st;
    bool existed = (stat(s_path, &st) == 0);
    FILE *f = fopen(s_path, "a");
    if (f != NULL) {
        if (!existed) write_header(f); /* First event ever: create it */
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
    /* Static, not stack: this hook runs inside every ESP_LOG* call,
     * on top of the caller's frames (sensor read -> I2C -> stdio).
     * 1024+1200 bytes of stack here overflowed the main task stack
     * on the first warning after event_log_init() and panicked
     * before any CSV write. Only the main task logs in this
     * firmware, and re-entry is already guarded above. */
    static char line[1024];
    va_list copy;
    va_copy(copy, args);
    vsnprintf(line, sizeof(line), format, copy);
    va_end(copy);
    if (!level_passes_file(level_from_line(line))) return ret;
    /* Stamp at capture time, so buffered pre-init lines keep their
     * own time rather than the init time. */
    static char stamped[1200];
    stamp_line(line, stamped, sizeof(stamped));
    if (s_active) {
        write_line(stamped);
    } else if (s_pending_count < PENDING_MAX) {
        snprintf(s_pending[s_pending_count++], sizeof(s_pending[0]), "%s", stamped);
    } else {
        snprintf(s_pending[s_pending_next], sizeof(s_pending[0]), "%s", stamped);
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
    if (mkdir("/sdcard/logs", 0777) != 0 && errno != EEXIST) {
        ESP_LOGW(TAG, "Could not create /sdcard/logs (errno %d); error log disabled",
                 errno);
        return ESP_FAIL;
    }
    /* Tag the file with the running firmware version and hardware
     * ID, e.g. errors_v1.5.0_ESP32C3-10003BDCB594.log. */
    snprintf(s_path, sizeof(s_path), "/sdcard/logs/errors_v%s_%s.log",
             config_firmware_version(), config_hardware_id());
    /* Deliberately do NOT create the file here: an empty error log
     * is noise. write_line() creates it on the first qualifying
     * event. */
    s_prev_vprintf = esp_log_set_vprintf(event_log_vprintf);
    s_active = true;
    /* Flush anything buffered before the SD card was ready, in
     * original order: on ring overflow s_pending_next points at the
     * oldest surviving entry, so iterate from there, wrapping. */
    for (int k = 0; k < s_pending_count; k++)
        write_line(s_pending[(s_pending_next + k) % PENDING_MAX]);
    s_pending_count = 0;
    ESP_LOGI(TAG, "Error log ready: %s (file level %d, max %u bytes, created on first error)",
             s_path, (int)s_file_level, (unsigned int)config_error_log_max_bytes());
    return ESP_OK;
}

const char *event_log_path(void) {
    return s_path;
}
