#include "config_manager.h"
#include "hardware_config.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_app_desc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <time.h>

static const char *TAG = "CONFIG";

static app_config_t s_config;
static bool s_loaded = false;
static char s_hardware_id[24];
static char s_firmware_version[32];
static char s_timezone_posix[TIMEZONE_MAX_LEN + 1] = "UTC0";

/* IANA-style names -> POSIX TZ strings. POSIX offsets are inverted
 * (EST5 means UTC-5) and DST rules use "M<month>.<week>.<weekday>/
 * <hour>" (weekday 0=Sunday). Anything not in this table that
 * contains a digit is passed through as a raw POSIX TZ string. */
static const struct { const char *name; const char *posix; } s_tz_table[] = {
    { "UTC",               "UTC0" },
    { "Etc/UTC",           "UTC0" },
    { "America/New_York",  "EST5EDT,M3.2.0/2,M11.1.0/2" },
    { "America/Chicago",   "CST6CDT,M3.2.0/2,M11.1.0/2" },
    { "America/Denver",    "MST7MDT,M3.2.0/2,M11.1.0/2" },
    { "America/Los_Angeles","PST8PDT,M3.2.0/2,M11.1.0/2" },
    { "America/Phoenix",   "MST7" },
    { "Europe/London",     "GMT0BST,M3.5.0/1,M10.5.0/2" },
    { "Europe/Paris",      "CET-1CEST,M3.5.0/2,M10.5.0/3" },
    { "Europe/Berlin",     "CET-1CEST,M3.5.0/2,M10.5.0/3" },
    { "Australia/Sydney",  "AEST-10AEDT,M10.1.0/2,M4.1.0/3" },
    { "Asia/Tokyo",        "JST-9" },
};

static void config_set_defaults(void) {
    memset(&s_config, 0, sizeof(s_config));
    snprintf(s_config.firmware_id, sizeof(s_config.firmware_id), "%s", DEFAULT_FIRMWARE_ID);
    snprintf(s_config.timezone, sizeof(s_config.timezone), "%s", DEFAULT_TIMEZONE);
    s_config.sample_interval_min = DEEP_SLEEP_DURATION_MIN;
}

static bool firmware_id_is_valid(const char *id) {
    if (id == NULL || id[0] == '\0' || strlen(id) > FIRMWARE_ID_MAX_LEN) return false;
    if (strcmp(id, ".") == 0 || strcmp(id, "..") == 0) return false;
    for (const char *p = id; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x21 || c == 0x7F) return false;
        switch (c) {
            case '/': case '\\': case ':': case '*': case '?':
            case '"': case '<': case '>': case '|':
                return false;
            default: break;
        }
    }
    return true;
}

static bool timestamp_is_valid_date(const char *ts) {
    if (ts == NULL || strlen(ts) < 10) return false;
    for (int i = 0; i < 10; i++) {
        if (i == 4 || i == 7) {
            if (ts[i] != '-') return false;
        } else if (ts[i] < '0' || ts[i] > '9') {
            return false;
        }
    }
    return true;
}

/* Minimal JSON accessors for the flat config schema (string and
 * numeric values only). Avoids a cJSON dependency, which is no
 * longer bundled in ESP-IDF v6 core. Returns 1 if found+parsed. */
static const char *json_find_value(const char *buf, const char *key) {
    char pattern[48];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);
    const char *p = strstr(buf, pattern);
    if (p == NULL) return NULL;
    p += strlen(pattern);
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}
static int json_get_string(const char *buf, const char *key, char *out, size_t out_size) {
    const char *p = json_find_value(buf, key);
    if (p == NULL || *p != '"') return 0;
    p++;
    size_t i = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        if (i + 1 < out_size) out[i++] = *p;
        p++;
    }
    out[i] = '\0';
    return *p == '"' && i > 0;
}
static int json_get_number(const char *buf, const char *key, double *out) {
    const char *p = json_find_value(buf, key);
    if (p == NULL) return 0;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p) return 0;
    *out = v;
    return 1;
}
static int json_get_bool(const char *buf, const char *key, bool *out) {
    const char *p = json_find_value(buf, key);
    if (p == NULL) return 0;
    if (strncmp(p, "true", 4) == 0) { *out = true; return 1; }
    if (strncmp(p, "false", 5) == 0) { *out = false; return 1; }
    return 0;
}

double config_sample_interval_min(void) {
    return s_config.sample_interval_min;
}

bool config_wait_for_time_sync(void) {
    return s_config.wait_for_time_sync;
}

esp_err_t config_set_wait_for_time_sync(bool wait) {
    s_config.wait_for_time_sync = wait;
    esp_err_t ret = config_save();
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "wait_for_time_sync=%s in RAM only; config_save failed",
                 wait ? "true" : "false");
    }
    return ret;
}

const app_config_t *config_get(void) {
    return &s_config;
}

void config_apply_timezone(void) {
    const char *posix = s_timezone_posix;
    for (size_t i = 0; i < sizeof(s_tz_table) / sizeof(s_tz_table[0]); i++) {
        if (strcmp(s_config.timezone, s_tz_table[i].name) == 0) {
            posix = s_tz_table[i].posix;
            break;
        }
    }
    if (posix == s_timezone_posix) {
        /* Not a known name: pass through if it looks like a POSIX
         * TZ string (contains a digit, e.g. "EST5EDT,..."), else
         * fall back to UTC rather than letting tzset() guess. */
        bool looks_posix = strchr(s_config.timezone, '0') || strchr(s_config.timezone, '1') ||
                           strchr(s_config.timezone, '2') || strchr(s_config.timezone, '3') ||
                           strchr(s_config.timezone, '4') || strchr(s_config.timezone, '5') ||
                           strchr(s_config.timezone, '6') || strchr(s_config.timezone, '7') ||
                           strchr(s_config.timezone, '8') || strchr(s_config.timezone, '9');
        if (looks_posix) {
            snprintf(s_timezone_posix, sizeof(s_timezone_posix), "%s", s_config.timezone);
        } else {
            ESP_LOGW(TAG, "Unknown timezone '%s'; falling back to UTC", s_config.timezone);
            snprintf(s_timezone_posix, sizeof(s_timezone_posix), "UTC0");
        }
    } else {
        snprintf(s_timezone_posix, sizeof(s_timezone_posix), "%s", posix);
    }
    setenv("TZ", s_timezone_posix, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone '%s' -> TZ=%s", s_config.timezone, s_timezone_posix);
}

const char *config_timezone_posix(void) {
    return s_timezone_posix;
}

const char *config_hardware_id(void) {
    if (s_hardware_id[0] == '\0') {
        uint8_t mac[6] = {0};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            snprintf(s_hardware_id, sizeof(s_hardware_id), "ESP32C3-%02X%02X%02X%02X%02X%02X",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        } else {
            snprintf(s_hardware_id, sizeof(s_hardware_id), "ESP32C3-UNKNOWN");
            ESP_LOGW(TAG, "esp_read_mac failed; hardware ID is UNKNOWN");
        }
    }
    return s_hardware_id;
}

const char *config_firmware_version(void) {
    if (s_firmware_version[0] == '\0') {
        const esp_app_desc_t *desc = esp_app_get_description();
        snprintf(s_firmware_version, sizeof(s_firmware_version), "%s",
                 desc != NULL && desc->version[0] != '\0' ? desc->version : "unknown");
    }
    return s_firmware_version;
}

esp_err_t config_save(void) {
    /* Write to a temp file, then rename: a power cut mid-write cannot
     * leave a truncated config.json behind. */
    const char *tmp_path = "/sdcard/config.json.tmp";
    FILE *f = fopen(tmp_path, "w");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open %s for writing", tmp_path);
        return ESP_FAIL;
    }
    fprintf(f, "{\n  \"firmware_id\": \"%s\",\n  \"sample_interval_min\": %g,\n  \"timezone\": \"%s\",\n  \"wait_for_time_sync\": %s",
            s_config.firmware_id, s_config.sample_interval_min,
            s_config.timezone, s_config.wait_for_time_sync ? "true" : "false");
    if (s_config.active_log[0] != '\0') {
        fprintf(f, ",\n  \"active_log\": \"%s\"", s_config.active_log);
    }
    fprintf(f, "\n}\n");
    fflush(f);
    fclose(f);
    /* FAT rename() refuses to overwrite an existing file (EEXIST),
     * so remove the destination first when it is already present. */
    if (rename(tmp_path, CONFIG_PATH) != 0) {
        if (errno != EEXIST) {
            ESP_LOGE(TAG, "Failed to rename %s -> %s (errno %d)", tmp_path, CONFIG_PATH, errno);
            return ESP_FAIL;
        }
        remove(CONFIG_PATH);
        if (rename(tmp_path, CONFIG_PATH) != 0) {
            ESP_LOGE(TAG, "Failed to rename %s -> %s after remove (errno %d)",
                     tmp_path, CONFIG_PATH, errno);
            return ESP_FAIL;
        }
    }
    return ESP_OK;
}

esp_err_t config_load(void) {
    config_set_defaults();

    FILE *f = fopen(CONFIG_PATH, "r");
    if (f == NULL) {
        ESP_LOGW(TAG, "%s not found; writing defaults", CONFIG_PATH);
        esp_err_t ret = config_save();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Could not write default config; continuing with in-memory defaults");
        }
        s_loaded = true;
        config_apply_timezone();
        return ret;
    }

    char buf[1024];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    /* No full JSON validation: the accessors simply miss keys they
     * cannot find/parse, leaving firmware defaults in place. */
    /* Canonical key is "firmware_id". The old "software_id" key is
     * still honoured on load only, so cards written by v1.1.0 keep
     * working; the next config_save() writes "firmware_id" only. */
    char fid[FIRMWARE_ID_MAX_LEN + 1];
    if (json_get_string(buf, "firmware_id", fid, sizeof(fid)) ||
        json_get_string(buf, "software_id", fid, sizeof(fid))) {
        if (firmware_id_is_valid(fid)) {
            snprintf(s_config.firmware_id, sizeof(s_config.firmware_id), "%s", fid);
        } else {
            ESP_LOGW(TAG, "Invalid firmware_id '%s' in %s; keeping '%s'",
                     fid, CONFIG_PATH, s_config.firmware_id);
        }
    }
    /* Canonical unit is MINUTES: "sample_interval_min" (fractional,
     * e.g. 0.25 = every 15 s). The old "sample_interval_sec" key is
     * still honoured on load only (converted /60) so a seconds-based
     * edit is not silently ignored; the next config_save() writes
     * "sample_interval_min" only. */
    double interval = 0;
    bool have_interval = json_get_number(buf, "sample_interval_min", &interval);
    if (!have_interval && json_get_number(buf, "sample_interval_sec", &interval)) {
        ESP_LOGW(TAG, "Legacy sample_interval_sec=%g s; converting to %g min "
                 "(next save writes sample_interval_min only)", interval, interval / 60.0);
        interval /= 60.0;
        have_interval = true;
    }
    if (have_interval) {
        /* Clamp: a too-short interval would spin the load rail. */
        if (interval < 0.05) s_config.sample_interval_min = 0.05;
        else if (interval > 1440) s_config.sample_interval_min = 1440;
        else s_config.sample_interval_min = interval;
    }
    char tz[TIMEZONE_MAX_LEN + 1];
    if (json_get_string(buf, "timezone", tz, sizeof(tz))) {
        snprintf(s_config.timezone, sizeof(s_config.timezone), "%s", tz);
    }
    char alog[ACTIVE_LOG_MAX_LEN + 1];
    if (json_get_string(buf, "active_log", alog, sizeof(alog))) {
        snprintf(s_config.active_log, sizeof(s_config.active_log), "%s", alog);
    }
    bool wait_sync = false;
    if (json_get_bool(buf, "wait_for_time_sync", &wait_sync)) {
        s_config.wait_for_time_sync = wait_sync;
    }

    s_loaded = true;
    ESP_LOGI(TAG, "Config loaded: firmware_id=%s sample_interval_min=%g timezone=%s wait_for_time_sync=%s%s%s",
             s_config.firmware_id, s_config.sample_interval_min,
             s_config.timezone, s_config.wait_for_time_sync ? "true" : "false",
             s_config.active_log[0] ? " active_log=" : "", s_config.active_log);
    config_apply_timezone();
    return ESP_OK;
}

static esp_err_t write_file_if_changed(const char *path, const char *content) {
    FILE *f = fopen(path, "r");
    if (f != NULL) {
        char existing[64] = {0};
        if (fgets(existing, sizeof(existing), f) != NULL &&
            strcmp(existing, content) == 0) {
            fclose(f);
            return ESP_OK; /* Already correct -- no SD wear */
        }
        fclose(f);
    }
    f = fopen(path, "w");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open %s for writing", path);
        return ESP_FAIL;
    }
    fputs(content, f);
    fflush(f);
    fclose(f);
    return ESP_OK;
}

esp_err_t config_ensure_identity_files(void) {
    if (!s_loaded) {
        ESP_LOGE(TAG, "config_ensure_identity_files called before config_load()");
        return ESP_ERR_INVALID_STATE;
    }
    /* Extensionless files in the SD root, named "_<ID/version>".
     * The "_" prefix (0x5F) sorts ahead of config.json and logs/ in
     * an alphabetical listing. Content is the same string plus a
     * newline. */
    struct { const char *path; const char *content; } files[3];
    files[0].path = s_config.firmware_id;
    files[0].content = s_config.firmware_id;
    files[1].path = config_hardware_id();
    files[1].content = config_hardware_id();
    files[2].path = config_firmware_version();
    files[2].content = config_firmware_version();
    char content[64];
    char full_path[80];
    esp_err_t ret = ESP_OK;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(full_path, sizeof(full_path), "/sdcard/_%s", files[i].path);
        snprintf(content, sizeof(content), "%s\n", files[i].content);
        if (write_file_if_changed(full_path, content) != ESP_OK) {
            ret = ESP_FAIL;
        }
    }
    return ret;
}

/* True if active_log still belongs to the current firmware+hardware
 * IDs: "FID_YYYYMMDD_HID.csv". */
static bool active_log_matches_current_ids(void) {
    const char *hid = config_hardware_id();
    char prefix[FIRMWARE_ID_MAX_LEN + 2];
    char suffix[24 + 6];
    snprintf(prefix, sizeof(prefix), "%s_", s_config.firmware_id);
    snprintf(suffix, sizeof(suffix), "_%s.csv", hid);
    size_t plen = strlen(prefix), slen = strlen(suffix);
    return s_config.active_log[0] != '\0' &&
           strlen(s_config.active_log) > plen + slen &&
           strncmp(s_config.active_log, prefix, plen) == 0 &&
           strcmp(s_config.active_log + strlen(s_config.active_log) - slen, suffix) == 0;
}

esp_err_t config_resolve_active_log(const char *utc_timestamp,
                                    char *out_path, size_t out_size) {
    if (!s_loaded) {
        ESP_LOGE(TAG, "config_resolve_active_log called before config_load()");
        return ESP_ERR_INVALID_STATE;
    }
    if (active_log_matches_current_ids()) {
        snprintf(out_path, out_size, "/sdcard/logs/%s", s_config.active_log);
        return ESP_OK;
    }
    if (!timestamp_is_valid_date(utc_timestamp)) {
        /* Do not persist a nodate file as the active log -- the next
         * wake with a sane RTC should mint a proper dated file. */
        ESP_LOGW(TAG, "Unusable UTC timestamp '%s'; logging to nodate.csv", utc_timestamp);
        snprintf(out_path, out_size, "/sdcard/logs/nodate.csv");
        return ESP_OK;
    }
    /* First entry for these IDs: mint the file name from the UTC
     * date the log started and persist it so later wakes append here.
     * utc_timestamp is "YYYY-MM-DD HH:MM:SS"; the name uses the
     * compact YYYYMMDD form, e.g. "FID_20261226_HID.csv". */
    int year = atoi(utc_timestamp);
    int mon = atoi(utc_timestamp + 5);
    int day = atoi(utc_timestamp + 8);
    snprintf(s_config.active_log, sizeof(s_config.active_log), "%s_%04d%02d%02d_%s.csv",
             s_config.firmware_id, year, mon, day, config_hardware_id());
    if (config_save() != ESP_OK) {
        ESP_LOGW(TAG, "Could not persist new active_log '%s' (will re-mint next wake)",
                 s_config.active_log);
    } else {
        ESP_LOGI(TAG, "New active log: %s", s_config.active_log);
    }
    snprintf(out_path, out_size, "/sdcard/logs/%s", s_config.active_log);
    return ESP_OK;
}
