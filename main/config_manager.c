#include "config_manager.h"
#include "hardware_config.h"
#include "esp_log.h"
#include "esp_log_level.h"
#include "event_log.h"
#include "esp_mac.h"
#include "esp_app_desc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <errno.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>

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
    snprintf(s_config.card_id, sizeof(s_config.card_id), "%s", DEFAULT_CARD_ID);
    snprintf(s_config.timezone, sizeof(s_config.timezone), "%s", DEFAULT_TIMEZONE);
    snprintf(s_config.timestamp_mode, sizeof(s_config.timestamp_mode), "both");
    snprintf(s_config.sensor_columns, sizeof(s_config.sensor_columns), "both");
    snprintf(s_config.temperature_unit, sizeof(s_config.temperature_unit), "celsius");
    snprintf(s_config.pressure_unit, sizeof(s_config.pressure_unit), "atm");
    s_config.sd_firmware_update = true;
    s_config.status_led_indicators = true;
    s_config.sample_interval_min = DEEP_SLEEP_DURATION_MIN;
    s_config.min_battery_voltage = 3.5f;
    s_config.new_log_on_poweron = true;
    s_config.error_log_max_bytes = 65536;
    s_config.humidity_average_samples = 3; /* offsets default to 0 */
    s_config.awake_hold_sec = 5; /* dev-friendly default: never sleep instantly on a fresh card */
    s_config.sd_fail_hold_sec = 10;
    snprintf(s_config.log_level_serial, sizeof(s_config.log_level_serial), "info");
    snprintf(s_config.log_level_file, sizeof(s_config.log_level_file), "warn");
}

static bool card_id_is_valid(const char *id) {
    if (id == NULL || id[0] == '\0' || strlen(id) > CARD_ID_MAX_LEN) return false;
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
 * longer bundled in ESP-IDF v6 core. Returns 1 if found+parsed.
 *
 * json_find_value() walks the top-level object structurally --
 * parsing each key string (honouring escapes) and skipping each
 * non-matching value (strings, numbers, literals, and nested
 * objects/arrays) -- instead of strstr() for "\"key\"". A
 * strstr() lookup matches the key text inside an earlier string
 * *value* (e.g. a custom_log_name containing
 * "min_battery_voltage") or a comment-like fragment, shadowing
 * the real key. The first top-level occurrence wins, as before. */
static const char *json_skip_ws(const char *p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    return p;
}

/* Advance past a JSON string starting at the opening quote.
 * Returns a pointer just past the closing quote, or NULL on
 * an unterminated string. */
static const char *json_skip_string(const char *p) {
    if (*p != '"') return NULL;
    p++;
    while (*p) {
        if (*p == '\\' && p[1]) { p += 2; continue; }
        if (*p == '"') return p + 1;
        p++;
    }
    return NULL;
}

/* Compare a JSON string at p (opening quote) with a plain key,
 * decoding backslash escapes. Returns true on exact match. */
static bool json_key_matches(const char *p, const char *key) {
    if (*p != '"') return false;
    p++;
    while (*p && *p != '"') {
        char c;
        if (*p == '\\' && p[1]) {
            switch (p[1]) {
                case 'n': c = '\n'; p += 2; break;
                case 't': c = '\t'; p += 2; break;
                case 'r': c = '\r'; p += 2; break;
                case 'b': c = '\b'; p += 2; break;
                case 'f': c = '\f'; p += 2; break;
                case '/': case '\\': case '"': c = p[1]; p += 2; break;
                case 'u': {
                    /* \uXXXX: only ASCII decodes to a plain char;
                     * non-ASCII keys never occur in this schema. */
                    unsigned v = 0;
                    for (int i = 0; i < 4; i++) {
                        char h = p[2 + i];
                        unsigned d;
                        if (h >= '0' && h <= '9') d = (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') d = (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') d = (unsigned)(h - 'A' + 10);
                        else break;
                        v = (v << 4) | d;
                    }
                    c = (char)(v < 128 ? v : '?');
                    p += 6;
                    break;
                }
                default: c = p[1]; p += 2; break;
            }
        } else {
            c = *p++;
        }
        if (*key != c) return false;
        key++;
    }
    return *p == '"' && *key == '\0';
}

/* Skip one JSON value starting at p. Returns a pointer just past
 * it, or NULL if malformed/unterminated. */
static const char *json_skip_value(const char *p) {
    p = json_skip_ws(p);
    if (*p == '"') return json_skip_string(p);
    if (*p == '{' || *p == '[') {
        /* Stack of expected closers: a single depth counter cannot
         * tell { from [, so {"a":[1} would be mis-skipped. */
        char stack[32];
        int depth = 0;
        stack[depth++] = (*p == '{') ? '}' : ']';
        p++;
        while (*p) {
            if (*p == '"') { p = json_skip_string(p); if (p == NULL) return NULL; continue; }
            if (*p == '{') {
                if (depth >= (int)sizeof(stack)) return NULL;
                stack[depth++] = '}';
            } else if (*p == '[') {
                if (depth >= (int)sizeof(stack)) return NULL;
                stack[depth++] = ']';
            } else if (*p == '}' || *p == ']') {
                if (--depth < 0 || *p != stack[depth]) return NULL;
                if (depth == 0) return p + 1;
            }
            p++;
        }
        return NULL;
    }
    /* Number, true, false, or null: consume to the next delimiter. */
    while (*p && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r') p++;
    return *p ? p : NULL;
}

static const char *json_find_value(const char *buf, const char *key) {
    const char *p = json_skip_ws(buf);
    if (*p != '{') return NULL;
    p++;
    p = json_skip_ws(p);
    if (*p == '}') return NULL;
    while (*p) {
        if (*p != '"') return NULL;
        bool match = json_key_matches(p, key);
        p = json_skip_string(p);
        if (p == NULL) return NULL;
        p = json_skip_ws(p);
        if (*p != ':') return NULL;
        p = json_skip_ws(p + 1);
        if (match) return p;
        p = json_skip_value(p);
        if (p == NULL) return NULL;
        p = json_skip_ws(p);
        if (*p == '}') return NULL;
        if (*p != ',') return NULL;
        p = json_skip_ws(p + 1);
    }
    return NULL;
}
static int json_get_string(const char *buf, const char *key, char *out, size_t out_size) {
    const char *p = json_find_value(buf, key);
    if (p == NULL || *p != '"') return 0;
    p++;
    size_t i = 0;
    bool terminated = false;
    while (*p && *p != '"') {
        char c;
        if (*p == '\\' && p[1]) {
            switch (p[1]) {
                case 'n': c = '\n'; p += 2; break;
                case 't': c = '\t'; p += 2; break;
                case 'r': c = '\r'; p += 2; break;
                case 'b': c = '\b'; p += 2; break;
                case 'f': c = '\f'; p += 2; break;
                case '/': case '\\': case '"': c = p[1]; p += 2; break;
                case 'u': {
                    /* \uXXXX: decode ASCII (the schema is ASCII);
                     * non-ASCII becomes '?', matching json_key_matches. */
                    unsigned v = 0; bool hex_ok = true;
                    for (int i = 0; i < 4; i++) {
                        char h = p[2 + i]; unsigned d;
                        if (h >= '0' && h <= '9') d = (unsigned)(h - '0');
                        else if (h >= 'a' && h <= 'f') d = (unsigned)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') d = (unsigned)(h - 'A' + 10);
                        else { hex_ok = false; break; }
                        v = (v << 4) | d;
                    }
                    if (hex_ok) { c = (char)(v < 128 ? v : '?'); p += 6; }
                    else { c = 'u'; p += 2; } /* malformed: keep 'u' */
                    break;
                }
                default:  c = p[1]; p += 2; break; /* unknown escape: keep char */
            }
        } else {
            c = *p++;
        }
        if (i + 1 < out_size) out[i++] = c;
    }
    terminated = (*p == '"');
    out[i] = '\0';
    /* Truncation still counts as a hit (callers validate the
     * decoded value); an unterminated string does not. */
    return terminated && i > 0;
}
static int json_get_number(const char *buf, const char *key, double *out) {
    const char *p = json_find_value(buf, key);
    if (p == NULL) return 0;
    /* JSON numbers only: strtod() also accepts hex floats and
     * 'inf'/'nan', which are not valid JSON. */
    if ((p[0] == '0' && (p[1] == 'x' || p[1] == 'X')) ||
        (p[0] != '-' && p[0] != '.' && (p[0] < '0' || p[0] > '9')))
        return 0;
    char *end = NULL;
    double v = strtod(p, &end);
    if (end == p || !isfinite(v)) return 0; /* NaN/inf/overflow rejected */
    /* The number must end at a JSON delimiter, not mid-token:
     * '3.5abc' must not be read as 3.5. */
    if (*end != '\0' && *end != ',' && *end != '}' && *end != ']' &&
        *end != ' ' && *end != '\t' && *end != '\n' && *end != '\r')
        return 0;
    *out = v;
    return 1;
}
static bool json_delim_after(const char *p) {
    return *p == '\0' || *p == ',' || *p == '}' || *p == ']' ||
           *p == ' ' || *p == '\t' || *p == '\n' || *p == '\r';
}

static int json_get_bool(const char *buf, const char *key, bool *out) {
    const char *p = json_find_value(buf, key);
    if (p == NULL) return 0;
    /* Whole token only: 'truex' must not parse as true. */
    if (strncmp(p, "true", 4) == 0 && json_delim_after(p + 4)) { *out = true; return 1; }
    if (strncmp(p, "false", 5) == 0 && json_delim_after(p + 5)) { *out = false; return 1; }
    return 0;
}

/* Read an entire text file into a malloc'd, NUL-terminated buffer.
 * The previous fixed 1024-byte fread() silently truncated longer
 * config.json files, dropping every key past byte 1023. Returns
 * NULL on fopen failure; caller frees. */
static char *read_text_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (f == NULL) return NULL;
    size_t cap = 1024, n = 0;
    char *buf = malloc(cap);
    if (buf == NULL) { fclose(f); return NULL; }
    for (;;) {
        if (n + 512 + 1 > cap) {
            cap *= 2;
            char *grown = realloc(buf, cap);
            if (grown == NULL) { free(buf); fclose(f); return NULL; }
            buf = grown;
        }
        size_t got = fread(buf + n, 1, 512, f);
        n += got;
        if (got < 512) {
            if (ferror(f)) { free(buf); fclose(f); return NULL; }
            break; /* EOF */
        }
    }
    fclose(f);
    buf[n] = '\0';
    return buf;
}

/* Copy `in` with // line comments and block comments
 * removed (outside string literals, so a value like "a//b" is
 * untouched). Comment characters become spaces, except newlines
 * are kept, so tokens can never be joined across a comment.
 * An unterminated block comment swallows the rest of the file.
 * Returns NULL only on allocation failure. */
static char *json_strip_comments(const char *in) {
    char *out = malloc(strlen(in) + 1);
    if (out == NULL) return NULL;
    size_t w = 0;
    bool in_string = false;
    for (size_t r = 0; in[r] != '\0'; r++) {
        if (in_string) {
            out[w++] = in[r];
            if (in[r] == '\\' && in[r + 1] != '\0') out[w++] = in[++r];
            else if (in[r] == '"') in_string = false;
            continue;
        }
        if (in[r] == '"') { in_string = true; out[w++] = in[r]; continue; }
        if (in[r] == '/' && in[r + 1] == '/') {
            while (in[r] != '\0' && in[r] != '\n') { out[w++] = ' '; r++; }
            continue; /* newline copied by the next iteration */
        }
        if (in[r] == '/' && in[r + 1] == '*') {
            r += 2;
            while (in[r] != '\0' && !(in[r] == '*' && in[r + 1] == '/')) {
                out[w++] = in[r] == '\n' ? '\n' : ' ';
                r++;
            }
            if (in[r] == '\0') break; /* unterminated: drop the rest */
            r++; /* leave r on '/', loop increment moves past it */
            continue;
        }
        out[w++] = in[r];
    }
    out[w] = '\0';
    return out;
}

static char *read_config_text(void) {
    char *raw = read_text_file(CONFIG_PATH);
    if (raw == NULL) return NULL;
    char *stripped = json_strip_comments(raw);
    free(raw);
    return stripped;
}

double config_sample_interval_min(void) {
    return s_loaded ? s_config.sample_interval_min : DEEP_SLEEP_DURATION_MIN;
}

float config_min_battery_voltage(void) {
    return s_loaded ? s_config.min_battery_voltage : 3.5f;
}

float config_peek_min_battery_voltage(void) {
    /* Pre-load peek used by the battery shutoff guard in main.c,
     * which runs after the SD card is mounted but before
     * config_load() has parsed the file. Reads only the raw
     * "min_battery_voltage" value from CONFIG_PATH (no defaults
     * written, no side effects);
     * falls back to the 3.5 V default when the card/file/key is
     * missing or invalid. */
    char *buf = read_config_text();
    if (buf == NULL) return 3.5f;
    double v = 0;
    bool ok = json_get_number(buf, "min_battery_voltage", &v) && v >= 0 && v <= 4.2;
    free(buf);
    return ok ? (float)v : 3.5f;
}

uint32_t config_awake_hold_sec(void) {
    return s_loaded ? s_config.awake_hold_sec : 5; /* dev-friendly default, as in config_set_defaults */
}

bool config_new_log_on_poweron(void) {
    return s_config.new_log_on_poweron;
}

uint32_t config_error_log_max_bytes(void) {
    return s_loaded ? s_config.error_log_max_bytes : 65536;
}

uint32_t config_sd_fail_hold_sec(void) {
    /* Before config_load() (e.g. no card to load from) the struct is
     * still zero-initialised, so fall back to the built-in default. */
    return s_loaded ? s_config.sd_fail_hold_sec : 10;
}

bool config_debug_console(void) {
    return s_config.debug_console;
}

bool config_status_led_indicators(void) {
    /* Zero-initialised (off) before config_load(), but the SD-mount
     * failure pattern fires before any config can be read -- so
     * default to on until a config has actually been loaded. */
    return s_loaded ? s_config.status_led_indicators : true;
}

bool config_simulated_deep_sleep(void) {
    /* Zero-initialised (false) before config_load(), so the
     * no-card path always takes real deep sleep. */
    return s_config.simulated_deep_sleep;
}

const char *config_timestamp_mode(void) {
    return s_config.timestamp_mode;
}

const char *config_sensor_columns(void) {
    return s_config.sensor_columns;
}

bool config_include_deltas(void) {
    return s_config.include_deltas;
}

bool config_humidity_averaging_enabled(void) {
    return s_config.humidity_averaging_enabled;
}

uint32_t config_humidity_average_samples(void) {
    return s_config.humidity_average_samples;
}

float config_sht41_humidity_offset_rh(void) {
    return s_config.sht41_humidity_offset_rh;
}

float config_bme280_humidity_offset_rh(void) {
    return s_config.bme280_humidity_offset_rh;
}

bool config_calibrate_humidity(void) {
    return s_config.calibrate_humidity;
}

float config_sht41_temperature_offset_c(void) {
    return s_config.sht41_temperature_offset_c;
}

float config_bme280_temperature_offset_c(void) {
    return s_config.bme280_temperature_offset_c;
}

bool config_calibrate_temperature(void) {
    return s_config.calibrate_temperature;
}

const char *config_temperature_unit(void) {
    return s_config.temperature_unit;
}

const char *config_pressure_unit(void) {
    return s_config.pressure_unit;
}

bool config_sd_firmware_update(void) {
    return s_config.sd_firmware_update;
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
    const char *posix = NULL;
    for (size_t i = 0; i < sizeof(s_tz_table) / sizeof(s_tz_table[0]); i++) {
        if (strcmp(s_config.timezone, s_tz_table[i].name) == 0) {
            posix = s_tz_table[i].posix;
            break;
        }
    }
    if (posix == NULL) {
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

static esp_log_level_t parse_log_level(const char *name, esp_log_level_t fallback) {
    if (name == NULL) return fallback;
    if (strcasecmp(name, "none") == 0) return ESP_LOG_NONE;
    if (strcasecmp(name, "error") == 0) return ESP_LOG_ERROR;
    if (strcasecmp(name, "warn") == 0 || strcasecmp(name, "warning") == 0) return ESP_LOG_WARN;
    if (strcasecmp(name, "info") == 0) return ESP_LOG_INFO;
    if (strcasecmp(name, "debug") == 0) return ESP_LOG_DEBUG;
    if (strcasecmp(name, "verbose") == 0) return ESP_LOG_VERBOSE;
    ESP_LOGW(TAG, "Unknown log level '%s'; keeping '%s'", name, fallback == ESP_LOG_NONE ? "none" : "(previous)");
    return fallback;
}

void config_apply_log_levels(void) {
    esp_log_level_t serial = parse_log_level(s_config.log_level_serial, ESP_LOG_INFO);
    esp_log_level_t file = parse_log_level(s_config.log_level_file, ESP_LOG_WARN);
    /* ESP_LOG macros gate on this global level before the event-log
     * hook runs, so the global level must be the max; the file
     * filter in event_log.c then drops anything above the file level. */
    esp_log_level_set("*", serial > file ? serial : file);
    event_log_set_file_level(file);
    ESP_LOGI(TAG, "Log levels: serial=%s file=%s (global=%d)",
             s_config.log_level_serial, s_config.log_level_file,
             (int)(serial > file ? serial : file));
}

/* Raw base MAC as 12 uppercase hex digits, e.g. "10003BDCB594".
 * "UNKNOWN" if esp_read_mac() fails. */
static const char *mac_hex(void) {
    static char s_mac_hex[13];
    if (s_mac_hex[0] == '\0') {
        uint8_t mac[6] = {0};
        if (esp_read_mac(mac, ESP_MAC_WIFI_STA) == ESP_OK) {
            snprintf(s_mac_hex, sizeof(s_mac_hex), "%02X%02X%02X%02X%02X%02X",
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        } else {
            snprintf(s_mac_hex, sizeof(s_mac_hex), "UNKNOWN");
            ESP_LOGW(TAG, "esp_read_mac failed; MAC is UNKNOWN");
        }
    }
    return s_mac_hex;
}

const char *config_hardware_id(void) {
    if (s_hardware_id[0] == '\0') {
        const char *hex = mac_hex();
        if (strcmp(hex, "UNKNOWN") == 0) {
            snprintf(s_hardware_id, sizeof(s_hardware_id), "ESP32C3-UNKNOWN");
        } else {
            snprintf(s_hardware_id, sizeof(s_hardware_id), "ESP32C3-%s", hex);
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

/* Write a JSON string literal with '"' and '\' escaped and
 * control characters emitted as \u00XX, so a value that came
 * from a hand-edited file (or from a decoded escape) can never
 * break out of its quotes and corrupt the file on the next save. */
static void write_json_string(FILE *f, const char *v) {
    fputc('"', f);
    for (const unsigned char *q = (const unsigned char *)v; *q; q++) {
        switch (*q) {
            case '"':  fputs("\\\"", f); break;
            case '\\': fputs("\\\\", f); break;
            case '\n': fputs("\\n", f); break;
            case '\r': fputs("\\r", f); break;
            case '\t': fputs("\\t", f); break;
            default:
                if (*q < 0x20) fprintf(f, "\\u%04x", *q);
                else fputc(*q, f);
        }
    }
    fputc('"', f);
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
    fprintf(f, "// Birdhouse Climate Logger configuration.\n// Edit the values below; // and /* */ comments are ignored.\n// A missing or bad value falls back to its default.\n");
    fprintf(f, "{\n  \"card_id\": "); write_json_string(f, s_config.card_id);
    fprintf(f, ",\n  \"sample_interval_min\": %g,\n  \"timezone\": ", (double)s_config.sample_interval_min);
    write_json_string(f, s_config.timezone);
    fprintf(f, ",\n  \"wait_for_time_sync\": %s,\n  \"awake_hold_sec\": %u,\n  \"sd_fail_hold_sec\": %u,\n  \"log_level_serial\": ", s_config.wait_for_time_sync ? "true" : "false",
            (unsigned int)s_config.awake_hold_sec, (unsigned int)s_config.sd_fail_hold_sec);
    write_json_string(f, s_config.log_level_serial);
    fprintf(f, ",\n  \"log_level_file\": "); write_json_string(f, s_config.log_level_file);
    fprintf(f, ",\n// Display: which timestamps and sensor columns go in the CSV log.");
    fprintf(f, "\n  \"timestamp_mode\": "); write_json_string(f, s_config.timestamp_mode);
    fprintf(f, ",\n  \"sensor_columns\": "); write_json_string(f, s_config.sensor_columns);
    fprintf(f, ",\n  \"include_deltas\": %s", s_config.include_deltas ? "true" : "false");
    fprintf(f, ",\n// Humidity: averaging, manual offsets, and one-shot calibration.\n// Set calibrate_humidity true only with both sensors side by side; it clears itself after one wake.");
    fprintf(f, "\n  \"humidity_averaging_enabled\": %s,\n  \"humidity_average_samples\": %u,\n  \"sht41_humidity_offset_rh\": %g,\n  \"bme280_humidity_offset_rh\": %g,\n  \"calibrate_humidity\": %s",
            s_config.humidity_averaging_enabled ? "true" : "false",
            (unsigned int)s_config.humidity_average_samples,
            (double)s_config.sht41_humidity_offset_rh,
            (double)s_config.bme280_humidity_offset_rh,
            s_config.calibrate_humidity ? "true" : "false");
    fprintf(f, ",\n// Temperature: manual offsets and one-shot calibration.\n// Set calibrate_temperature true only with both sensors side by side; it clears itself after one wake.");
    fprintf(f, "\n  \"sht41_temperature_offset_c\": %g,\n  \"bme280_temperature_offset_c\": %g,\n  \"calibrate_temperature\": %s",
            (double)s_config.sht41_temperature_offset_c,
            (double)s_config.bme280_temperature_offset_c,
            s_config.calibrate_temperature ? "true" : "false");
    fprintf(f, ",\n// Logged units (converted at CSV write time only).");
    fprintf(f, "\n  \"temperature_unit\": "); write_json_string(f, s_config.temperature_unit);
    fprintf(f, ",\n  \"pressure_unit\": "); write_json_string(f, s_config.pressure_unit);
    fprintf(f, ",\n  \"sd_firmware_update\": %s", s_config.sd_firmware_update ? "true" : "false");
    fprintf(f, ",\n// Battery shutoff: skip the cycle below this voltage; 0 disables.");
    fprintf(f, "\n  \"min_battery_voltage\": %g", (double)s_config.min_battery_voltage);
    fprintf(f, ",\n  \"error_log_max_bytes\": %u", (unsigned int)s_config.error_log_max_bytes);
    fprintf(f, ",\n// Log files and the serial debug console.");
    fprintf(f, "\n  \"new_log_on_poweron\": %s,\n  \"custom_log_name\": ", s_config.new_log_on_poweron ? "true" : "false");
    write_json_string(f, s_config.custom_log_name);
    fprintf(f, ",\n  \"active_log_READ_ONLY\": "); write_json_string(f, s_config.active_log_read_only);
    fprintf(f, ",\n  \"debug_console\": %s,\n  \"simulated_deep_sleep\": %s,\n  \"status_led_indicators\": %s", s_config.debug_console ? "true" : "false", s_config.simulated_deep_sleep ? "true" : "false", s_config.status_led_indicators ? "true" : "false");
    /* active_log_READ_ONLY is firmware-managed: it records the
     * current log file, but editing it by hand has no effect --
     * files are minted/reused per new_log_on_poweron and
     * custom_log_name. */
    fprintf(f, "\n}\n");
    fflush(f);
    fsync(fileno(f)); /* commit the temp file before the rename */
    fclose(f);
    /* FAT rename() refuses to overwrite an existing file (EEXIST).
     * Move the old config aside first, then rename the new one in:
     * a power cut between the two leaves the old file at .bak
     * (recoverable) instead of leaving NO config.json at all, as
     * the previous remove()-then-rename sequence did. */
    const char *bak_path = "/sdcard/config.json.bak";
    bool had_old = (rename(CONFIG_PATH, bak_path) == 0);
    if (rename(tmp_path, CONFIG_PATH) != 0) {
        ESP_LOGE(TAG, "Failed to rename %s -> %s (errno %d)", tmp_path, CONFIG_PATH, errno);
        if (had_old) rename(bak_path, CONFIG_PATH); /* restore old config */
        return ESP_FAIL;
    }
    if (had_old) remove(bak_path);
    return ESP_OK;
}
esp_err_t config_record_humidity_calibration(float sht41_delta_rh, float bme280_delta_rh) {
    const float max_offset = 20.0f;
    float old_sht41 = s_config.sht41_humidity_offset_rh;
    float old_bme280 = s_config.bme280_humidity_offset_rh;
    bool old_flag = s_config.calibrate_humidity;
    float new_sht41 = old_sht41 + sht41_delta_rh;
    float new_bme280 = old_bme280 + bme280_delta_rh;
    s_config.sht41_humidity_offset_rh = new_sht41 < -max_offset ? -max_offset : new_sht41 > max_offset ? max_offset : new_sht41;
    s_config.bme280_humidity_offset_rh = new_bme280 < -max_offset ? -max_offset : new_bme280 > max_offset ? max_offset : new_bme280;
    s_config.calibrate_humidity = false;
    esp_err_t ret = config_save();
    if (ret != ESP_OK) {
        s_config.sht41_humidity_offset_rh = old_sht41;
        s_config.bme280_humidity_offset_rh = old_bme280;
        s_config.calibrate_humidity = old_flag;
    }
    return ret;
}


esp_err_t config_record_temperature_calibration(float sht41_delta_c, float bme280_delta_c) {
    const float max_offset = 10.0f;
    float old_sht41 = s_config.sht41_temperature_offset_c;
    float old_bme280 = s_config.bme280_temperature_offset_c;
    bool old_flag = s_config.calibrate_temperature;
    float new_sht41 = old_sht41 + sht41_delta_c;
    float new_bme280 = old_bme280 + bme280_delta_c;
    s_config.sht41_temperature_offset_c = new_sht41 < -max_offset ? -max_offset : new_sht41 > max_offset ? max_offset : new_sht41;
    s_config.bme280_temperature_offset_c = new_bme280 < -max_offset ? -max_offset : new_bme280 > max_offset ? max_offset : new_bme280;
    s_config.calibrate_temperature = false;
    esp_err_t ret = config_save();
    if (ret != ESP_OK) {
        s_config.sht41_temperature_offset_c = old_sht41;
        s_config.bme280_temperature_offset_c = old_bme280;
        s_config.calibrate_temperature = old_flag;
    }
    return ret;
}


esp_err_t config_load(void) {
    config_set_defaults();

    char *buf = read_config_text();
    if (buf == NULL) {
        ESP_LOGW(TAG, "%s not found; writing defaults", CONFIG_PATH);
        esp_err_t ret = config_save();
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "Could not write default config; continuing with in-memory defaults");
        }
        s_loaded = true;
        config_apply_timezone();
        config_apply_log_levels();
        ESP_LOGI(TAG, "Config validation: defaults written (no config.json found)");
        return ret;
    }

    /* No full JSON validation: the accessors simply miss keys they
     * cannot find/parse, leaving firmware defaults in place. */
    /* Canonical key is "card_id". The old "firmware_id" and
     * "software_id" keys are still honoured on load only, so cards
     * written by earlier firmware keep working; the next
     * config_save() writes "card_id" only. */
    char fid[CARD_ID_MAX_LEN + 1];
    /* Try each key in order and use the first *valid* one: a
     * present-but-invalid card_id must not shadow a valid legacy
     * firmware_id/software_id. */
    static const char *id_keys[] = { "card_id", "firmware_id", "software_id" };
    for (size_t ki = 0; ki < sizeof(id_keys) / sizeof(id_keys[0]); ki++) {
        if (!json_get_string(buf, id_keys[ki], fid, sizeof(fid))) continue;
        if (card_id_is_valid(fid)) {
            snprintf(s_config.card_id, sizeof(s_config.card_id), "%s", fid);
            break;
        }
        ESP_LOGW(TAG, "Invalid %s '%s' in %s; trying next key",
                 id_keys[ki], fid, CONFIG_PATH);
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
        /* Reject characters that would corrupt the file when
         * config_save() writes the value back inside quotes. */
        bool tz_bad = false;
        for (const char *q = tz; *q; q++) {
            if ((unsigned char)*q < 0x21 || *q == '"' || *q == '\\') { tz_bad = true; break; }
        }
        if (tz_bad) {
            ESP_LOGW(TAG, "Invalid timezone '%s' (quote/backslash/control); keeping '%s'", tz, s_config.timezone);
        } else {
            snprintf(s_config.timezone, sizeof(s_config.timezone), "%s", tz);
        }
    }
    char tmode[sizeof(s_config.timestamp_mode)] = "";
    if (json_get_string(buf, "timestamp_mode", tmode, sizeof(tmode))) {
        if (strcasecmp(tmode, "both") == 0) snprintf(s_config.timestamp_mode, sizeof(s_config.timestamp_mode), "both");
        else if (strcasecmp(tmode, "utc") == 0) snprintf(s_config.timestamp_mode, sizeof(s_config.timestamp_mode), "utc");
        else if (strcasecmp(tmode, "local") == 0) snprintf(s_config.timestamp_mode, sizeof(s_config.timestamp_mode), "local");
        else ESP_LOGW(TAG, "Invalid timestamp_mode '%s'; keeping '%s'", tmode, s_config.timestamp_mode);
    }
    char smode[sizeof(s_config.sensor_columns)] = "";
    if (json_get_string(buf, "sensor_columns", smode, sizeof(smode))) {
        if (strcasecmp(smode, "both") == 0) snprintf(s_config.sensor_columns, sizeof(s_config.sensor_columns), "both");
        else if (strcasecmp(smode, "sht41") == 0) snprintf(s_config.sensor_columns, sizeof(s_config.sensor_columns), "sht41");
        else if (strcasecmp(smode, "bme280") == 0) snprintf(s_config.sensor_columns, sizeof(s_config.sensor_columns), "bme280");
        else if (strcasecmp(smode, "fused") == 0) snprintf(s_config.sensor_columns, sizeof(s_config.sensor_columns), "fused");
        else ESP_LOGW(TAG, "Invalid sensor_columns '%s'; keeping '%s'", smode, s_config.sensor_columns);
    }
    bool deltas = false;
    if (json_get_bool(buf, "include_deltas", &deltas)) {
        s_config.include_deltas = deltas;
    }
    bool hum_avg = false;
    if (json_get_bool(buf, "humidity_averaging_enabled", &hum_avg)) {
        s_config.humidity_averaging_enabled = hum_avg;
    }
    double hum_samples = 0;
    if (json_get_number(buf, "humidity_average_samples", &hum_samples)) {
        if (hum_samples < 1) s_config.humidity_average_samples = 1;
        else if (hum_samples > 10) s_config.humidity_average_samples = 10;
        else s_config.humidity_average_samples = (uint32_t)hum_samples;
    }
    double hum_off = 0;
    if (json_get_number(buf, "sht41_humidity_offset_rh", &hum_off)) {
        s_config.sht41_humidity_offset_rh = (float)(hum_off < -20 ? -20 : hum_off > 20 ? 20 : hum_off);
    }
    if (json_get_number(buf, "bme280_humidity_offset_rh", &hum_off)) {
        s_config.bme280_humidity_offset_rh = (float)(hum_off < -20 ? -20 : hum_off > 20 ? 20 : hum_off);
    }
    bool calibrate_hum = false;
    if (json_get_bool(buf, "calibrate_humidity", &calibrate_hum)) {
        s_config.calibrate_humidity = calibrate_hum;
    }
    double temp_off = 0;
    if (json_get_number(buf, "sht41_temperature_offset_c", &temp_off)) {
        s_config.sht41_temperature_offset_c = (float)(temp_off < -10 ? -10 : temp_off > 10 ? 10 : temp_off);
    }
    if (json_get_number(buf, "bme280_temperature_offset_c", &temp_off)) {
        s_config.bme280_temperature_offset_c = (float)(temp_off < -10 ? -10 : temp_off > 10 ? 10 : temp_off);
    }
    bool calibrate_temp = false;
    if (json_get_bool(buf, "calibrate_temperature", &calibrate_temp)) {
        s_config.calibrate_temperature = calibrate_temp;
    }
    char tunit[sizeof(s_config.temperature_unit)] = "";
    if (json_get_string(buf, "temperature_unit", tunit, sizeof(tunit))) {
        if (strcasecmp(tunit, "celsius") == 0 || strcasecmp(tunit, "c") == 0)
            snprintf(s_config.temperature_unit, sizeof(s_config.temperature_unit), "celsius");
        else if (strcasecmp(tunit, "fahrenheit") == 0 || strcasecmp(tunit, "f") == 0)
            snprintf(s_config.temperature_unit, sizeof(s_config.temperature_unit), "fahrenheit");
        else ESP_LOGW(TAG, "Invalid temperature_unit '%s'; keeping '%s'", tunit, s_config.temperature_unit);
    }
    char punit[sizeof(s_config.pressure_unit)] = "";
    if (json_get_string(buf, "pressure_unit", punit, sizeof(punit))) {
        if (strcasecmp(punit, "hpa") == 0) snprintf(s_config.pressure_unit, sizeof(s_config.pressure_unit), "hpa");
        else if (strcasecmp(punit, "kpa") == 0) snprintf(s_config.pressure_unit, sizeof(s_config.pressure_unit), "kpa");
        else if (strcasecmp(punit, "atm") == 0) snprintf(s_config.pressure_unit, sizeof(s_config.pressure_unit), "atm");
        else if (strcasecmp(punit, "pa") == 0) snprintf(s_config.pressure_unit, sizeof(s_config.pressure_unit), "pa");
        else ESP_LOGW(TAG, "Invalid pressure_unit '%s'; keeping '%s'", punit, s_config.pressure_unit);
    }
    bool sd_update = true;
    if (json_get_bool(buf, "sd_firmware_update", &sd_update)) {
        s_config.sd_firmware_update = sd_update;
    }
    char alog[ACTIVE_LOG_MAX_LEN + 1];
    /* Current name first, legacy "active_log" as a load-only alias.
     * It is a bare filename under /sdcard/data: reject separators
     * and quote/backslash/control characters so a hand edit cannot
     * steer writes elsewhere or corrupt the next config_save(). */
    if (json_get_string(buf, "active_log_READ_ONLY", alog, sizeof(alog)) ||
        json_get_string(buf, "active_log", alog, sizeof(alog))) {
        bool alog_bad = false;
        for (const char *q = alog; *q; q++) {
            if ((unsigned char)*q < 0x21 || *q == '"' || *q == '\\' || *q == '/') { alog_bad = true; break; }
        }
        if (alog_bad) {
            ESP_LOGW(TAG, "Invalid active_log_READ_ONLY '%s'; ignoring it", alog);
        } else {
            snprintf(s_config.active_log_read_only, sizeof(s_config.active_log_read_only), "%s", alog);
        }
    }
    bool nlp = true;
    if (json_get_bool(buf, "new_log_on_poweron", &nlp)) {
        s_config.new_log_on_poweron = nlp;
    }
    char cln[ACTIVE_LOG_MAX_LEN + 1];
    if (json_get_string(buf, "custom_log_name", cln, sizeof(cln))) {
        if (cln[0] != '\0' && card_id_is_valid(cln)) {
            snprintf(s_config.custom_log_name, sizeof(s_config.custom_log_name), "%s", cln);
        } else if (cln[0] != '\0') {
            ESP_LOGW(TAG, "Invalid custom_log_name '%s' (path separators/illegal chars); ignoring it", cln);
        }
    }
    bool wait_sync = false;
    if (json_get_bool(buf, "wait_for_time_sync", &wait_sync)) {
        s_config.wait_for_time_sync = wait_sync;
    }
    double min_volt = 0;
    if (json_get_number(buf, "min_battery_voltage", &min_volt)) {
        if (min_volt < 0 || min_volt > 4.2) {
            ESP_LOGW(TAG, "Invalid min_battery_voltage %g (must be 0..4.2); keeping %g",
                     min_volt, (double)s_config.min_battery_voltage);
        } else {
            s_config.min_battery_voltage = (float)min_volt; /* 0 disables the check */
        }
    }
    double hold = 0;
    if (json_get_number(buf, "awake_hold_sec", &hold)) {
        if (hold < 0) s_config.awake_hold_sec = 0;
        else if (hold > 3600) s_config.awake_hold_sec = 3600;
        else s_config.awake_hold_sec = (uint32_t)hold;
    }
    double sd_hold = 0;
    if (json_get_number(buf, "sd_fail_hold_sec", &sd_hold)) {
        if (sd_hold < 0) s_config.sd_fail_hold_sec = 0;
        else if (sd_hold > 3600) s_config.sd_fail_hold_sec = 3600;
        else s_config.sd_fail_hold_sec = (uint32_t)sd_hold;
    }
    double elog_max = 0;
    if (json_get_number(buf, "error_log_max_bytes", &elog_max)) {
        if (elog_max < 4096) s_config.error_log_max_bytes = 4096;
        else if (elog_max > 1048576) s_config.error_log_max_bytes = 1048576;
        else s_config.error_log_max_bytes = (uint32_t)elog_max;
    }
    bool dbg = false;
    if (json_get_bool(buf, "debug_console", &dbg)) {
        s_config.debug_console = dbg;
    }
    bool led_ind = true;
    if (json_get_bool(buf, "status_led_indicators", &led_ind)) {
        s_config.status_led_indicators = led_ind;
    }
    bool sim_sleep = false;
    if (json_get_bool(buf, "simulated_deep_sleep", &sim_sleep)) {
        s_config.simulated_deep_sleep = sim_sleep;
    }
    /* Validate against the known levels instead of copying raw:
     * an unvalidated value would be written back verbatim by
     * config_save() and could inject quotes into the JSON. */
    static const char *level_names[] = { "none", "error", "warn", "warning", "info", "debug", "verbose" };
    char lvl[16];
    if (json_get_string(buf, "log_level_serial", lvl, sizeof(lvl)) && lvl[0]) {
        bool ok = false;
        for (size_t i = 0; i < sizeof(level_names) / sizeof(level_names[0]); i++)
            if (strcasecmp(lvl, level_names[i]) == 0) ok = true;
        if (ok) snprintf(s_config.log_level_serial, sizeof(s_config.log_level_serial), "%s", lvl);
        else ESP_LOGW(TAG, "Invalid log_level_serial '%s'; keeping '%s'", lvl, s_config.log_level_serial);
    }
    if (json_get_string(buf, "log_level_file", lvl, sizeof(lvl)) && lvl[0]) {
        bool ok = false;
        for (size_t i = 0; i < sizeof(level_names) / sizeof(level_names[0]); i++)
            if (strcasecmp(lvl, level_names[i]) == 0) ok = true;
        if (ok) snprintf(s_config.log_level_file, sizeof(s_config.log_level_file), "%s", lvl);
        else ESP_LOGW(TAG, "Invalid log_level_file '%s'; keeping '%s'", lvl, s_config.log_level_file);
    }
    /* One-time validation summary: one line per field that
     * was defaulted, clamped, or read from a legacy key, so a bad
     * hand edit is visible at boot instead of silently ignored. */
    char notes[256] = "";
    if (!json_get_string(buf, "card_id", fid, sizeof(fid)) &&
        !json_get_string(buf, "firmware_id", fid, sizeof(fid)) &&
        !json_get_string(buf, "software_id", fid, sizeof(fid)))
        strncat(notes, " card_id=defaulted;", sizeof(notes) - strlen(notes) - 1);
    if (!have_interval) strncat(notes, " sample_interval_min=defaulted;", sizeof(notes) - strlen(notes) - 1);
    if (have_interval && (interval < 0.05 || interval > 1440)) strncat(notes, " sample_interval_min=clamped;", sizeof(notes) - strlen(notes) - 1);
    if (!json_get_string(buf, "timezone", tz, sizeof(tz))) strncat(notes, " timezone=defaulted;", sizeof(notes) - strlen(notes) - 1);
    if (hold > 3600 || hold < 0) strncat(notes, " awake_hold_sec=clamped;", sizeof(notes) - strlen(notes) - 1);
    if (sd_hold > 3600 || sd_hold < 0) strncat(notes, " sd_fail_hold_sec=clamped;", sizeof(notes) - strlen(notes) - 1);
    if (s_config.awake_hold_sec > 0) {
        ESP_LOGI(TAG, "awake_hold_sec=%u: device stays awake %u s after each cycle for programming; set 0 to sleep immediately",
                 (unsigned int)s_config.awake_hold_sec, (unsigned int)s_config.awake_hold_sec);
    }
    if (notes[0]) ESP_LOGW(TAG, "Config validation:%s", notes);

    free(buf);
    s_loaded = true;
    ESP_LOGI(TAG, "Config loaded: card_id=%s sample_interval_min=%g timezone=%s wait_for_time_sync=%s awake_hold_sec=%u%s%s",
             s_config.card_id, s_config.sample_interval_min,
             s_config.timezone, s_config.wait_for_time_sync ? "true" : "false",
             (unsigned int)s_config.awake_hold_sec,
             s_config.active_log_read_only[0] ? " active_log_READ_ONLY=" : "", s_config.active_log_read_only);
    config_apply_timezone();
    config_apply_log_levels();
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
    /* Extensionless identity files in the SD root, with explicit
     * prefixes so the meaning survives a bare filename listing:
     *   _Firmware_v<version>   e.g. _Firmware_v1.3.0
     *   _MAC_<12 hex digits>   e.g. _MAC_10003BDCB594
     *   _Card_ID_<card_id> e.g. _Card_ID_HOMEKITCHEN-01
     * All three carry a leading "_" (0x5F), so they sort ahead
     * of config.json and logs/. Content is the bare value plus
     * a newline. */
    char fw_name[48], mac_name[32], card_name[48];
    snprintf(fw_name, sizeof(fw_name), "_Firmware_v%s", config_firmware_version());
    snprintf(mac_name, sizeof(mac_name), "_MAC_%s", mac_hex());
    snprintf(card_name, sizeof(card_name), "_Card_ID_%s", s_config.card_id);
    struct { const char *name; const char *content; } files[3];
    files[0].name = fw_name;
    files[0].content = config_firmware_version();
    files[1].name = mac_name;
    files[1].content = mac_hex();
    files[2].name = card_name;
    files[2].content = s_config.card_id;
    char content[64];
    char full_path[80];
    esp_err_t ret = ESP_OK;
    for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
        snprintf(full_path, sizeof(full_path), "/sdcard/%s", files[i].name);
        snprintf(content, sizeof(content), "%s\n", files[i].content);
        if (write_file_if_changed(full_path, content) != ESP_OK) {
            ret = ESP_FAIL;
        }
    }
    /* Remove stale identity files left by a previous firmware ID
     * or firmware version (e.g. renaming BIRDHOUSE-01 ->
     * HOMEKITCHEN-01 used to leave "_Card_ID_BIRDHOUSE-01" behind,
     * and upgrading left "_Firmware_v1.2.0" behind). Only
     * files matching a known identity pattern ("_Firmware_v*",
     * "_Card_ID_*", legacy "Card_ID_*", "_MAC_*") that are not
     * one of the three just written are stale and deleted --
     * other "_"-prefixed user files are left alone. EXCEPT
     * "_MAC_" files: those are a provenance record of every
     * device that has ever used this card, so previous hardware
     * numbers are preserved, not deleted. */
    DIR *dir = opendir("/sdcard");
    if (dir != NULL) {
        struct dirent *ent;
        while ((ent = readdir(dir)) != NULL) {
            /* Only ever delete files matching a known identity
             * pattern. A blanket "_"-prefix rule also deleted
             * user files such as _notes.txt or _backup.bin.
             * "Card_ID_" catches pre-underscore files from old cards. */
            if (strncmp(ent->d_name, "_Firmware_v", 11) != 0 &&
                strncmp(ent->d_name, "_Card_ID_", 9) != 0 &&
                strncmp(ent->d_name, "Card_ID_", 8) != 0 &&
                strncmp(ent->d_name, "_MAC_", 5) != 0) continue;
            bool current = false;
            for (size_t i = 0; i < sizeof(files) / sizeof(files[0]); i++) {
                if (strcmp(ent->d_name, files[i].name) == 0) { current = true; break; }
            }
            if (current) continue;
            /* Preserve previous hardware numbers: "_MAC_XXXXXXXXXXXX". */
            if (strncmp(ent->d_name, "_MAC_", 5) == 0 &&
                strlen(ent->d_name) == 17) {
                bool all_hex = true;
                for (int i = 5; i < 17; i++) {
                    char c = ent->d_name[i];
                    if (!((c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'))) { all_hex = false; break; }
                }
                if (all_hex) {
                    ESP_LOGI(TAG, "Preserving previous MAC identity file %s", ent->d_name);
                    continue;
                }
            }
            if (snprintf(full_path, sizeof(full_path), "/sdcard/%s", ent->d_name) >= (int)sizeof(full_path)) {
                continue; /* Name too long for our buffer; not an identity file */
            }
            struct stat st;
            if (stat(full_path, &st) != 0 || S_ISDIR(st.st_mode)) continue;
            if (remove(full_path) == 0) {
                ESP_LOGI(TAG, "Removed stale identity file %s", ent->d_name);
            } else {
                ESP_LOGW(TAG, "Could not remove stale identity file %s (errno %d)",
                         ent->d_name, errno);
            }
        }
        closedir(dir);
    }
    return ret;
}

/* True if active_log_read_only still belongs to the current
 * firmware ID, version and hardware ID (which embeds the MAC):
 * "<card_id>_v<version>_YYYYMMDD_HHMMSS_HID.csv". A custom_log_name
 * file also counts as current (it is the same name every wake). */
static bool active_log_matches_current_ids(void) {
    if (s_config.custom_log_name[0] != '\0') {
        return strcmp(s_config.active_log_read_only, s_config.custom_log_name) == 0;
    }
    const char *hid = config_hardware_id();
    const char *ver = config_firmware_version();
    char prefix[CARD_ID_MAX_LEN + 2 + 32];
    char suffix[24 + 6];
    snprintf(prefix, sizeof(prefix), "%s_v%s_", s_config.card_id, ver);
    snprintf(suffix, sizeof(suffix), "_%s.csv", hid);
    size_t plen = strlen(prefix), slen = strlen(suffix);
    return s_config.active_log_read_only[0] != '\0' &&
           strlen(s_config.active_log_read_only) > plen + slen &&
           strncmp(s_config.active_log_read_only, prefix, plen) == 0 &&
           strcmp(s_config.active_log_read_only + strlen(s_config.active_log_read_only) - slen, suffix) == 0;
}

esp_err_t config_resolve_active_log(const char *utc_timestamp, bool is_power_on,
                                    char *out_path, size_t out_size) {
    if (!s_loaded) {
        ESP_LOGE(TAG, "config_resolve_active_log called before config_load()");
        return ESP_ERR_INVALID_STATE;
    }
    /* A non-blank custom_log_name overrides everything: append to
     * this one file, no regard for timestamps, IDs, or power state. */
    if (s_config.custom_log_name[0] != '\0') {
        if (strcmp(s_config.active_log_read_only, s_config.custom_log_name) != 0) {
            snprintf(s_config.active_log_read_only, sizeof(s_config.active_log_read_only),
                     "%s", s_config.custom_log_name);
            if (config_save() != ESP_OK) {
                ESP_LOGW(TAG, "Could not persist active_log_READ_ONLY '%s' (read-only, informational)",
                         s_config.active_log_read_only);
            }
        }
        snprintf(out_path, out_size, "/sdcard/data/%s", s_config.custom_log_name);
        return ESP_OK;
    }
    /* Non-power-on wakes (deep-sleep timer wakes and simulated
     * deep-sleep restarts) append to the current file (when the
     * reuse rules allow it); only a true power-on mints a new one. */
    if ((!is_power_on || !s_config.new_log_on_poweron) && active_log_matches_current_ids()) {
        snprintf(out_path, out_size, "/sdcard/data/%s", s_config.active_log_read_only);
        return ESP_OK;
    }
    if (!timestamp_is_valid_date(utc_timestamp) || strlen(utc_timestamp) < 19) {
        /* Fallback timestamp (1970-01-01 ...): still mint a unique
         * file, but do not record it as the last good active_log. */
        ESP_LOGW(TAG, "Unusable UTC timestamp '%s'; logging to nodate_%s.csv",
                 utc_timestamp, config_hardware_id());
        snprintf(out_path, out_size, "/sdcard/data/nodate_%s.csv", config_hardware_id());
        return ESP_OK;
    }
    /* Mint a new file (power-on with new_log_on_poweron, or no
     * current file to reuse). The full UTC timestamp
     * (YYYYMMDD_HHMMSS) makes the name unique across wakes on the
     * same day; a _1/_2 suffix disambiguates two wakes in the same
     * second. Format: <card_id>_v<version>_YYYYMMDD_HHMMSS_HID.csv. */
    int year = atoi(utc_timestamp), mon = atoi(utc_timestamp + 5), day = atoi(utc_timestamp + 8);
    int hh = atoi(utc_timestamp + 11), mm = atoi(utc_timestamp + 14), ss = atoi(utc_timestamp + 17);
    char base[192], candidate[192], full[224];
    if (snprintf(base, sizeof(base), "%s_v%s_%04d%02d%02d_%02d%02d%02d_%s",
                 s_config.card_id, config_firmware_version(), year, mon, day, hh, mm, ss,
                 config_hardware_id()) >= (int)sizeof(base)) {
        ESP_LOGE(TAG, "Log filename too long for card_id/version/hardware_id");
        return ESP_FAIL;
    }
    bool minted = false;
    for (int suffix = 0; suffix <= 99; suffix++) {
        int n = (suffix == 0) ? snprintf(candidate, sizeof(candidate), "%s.csv", base)
                              : snprintf(candidate, sizeof(candidate), "%s_%d.csv", base, suffix);
        if (n < 0 || (size_t)n >= sizeof(candidate)) {
            ESP_LOGE(TAG, "Log filename too long");
            return ESP_FAIL;
        }
        snprintf(full, sizeof(full), "/sdcard/data/%s", candidate);
        struct stat st;
        if (stat(full, &st) != 0) { minted = true; break; /* Does not exist yet: mint it */ }
    }
    if (!minted) {
        /* All 100 names for this second already exist: appending to
         * the last one would silently merge two wakes into one file. */
        ESP_LOGE(TAG, "No free log filename for %s (100 candidates exist)", base);
        return ESP_FAIL;
    }
    if (strlen(candidate) > ACTIVE_LOG_MAX_LEN) {
        ESP_LOGE(TAG, "Log filename '%s' exceeds %d chars", candidate, ACTIVE_LOG_MAX_LEN);
        return ESP_FAIL;
    }
    memcpy(s_config.active_log_read_only, candidate, strlen(candidate) + 1);
    if (config_save() != ESP_OK) {
        ESP_LOGW(TAG, "Could not persist active_log_READ_ONLY '%s' (read-only, informational)",
                 s_config.active_log_read_only);
    }
    ESP_LOGI(TAG, "New log file: %s", s_config.active_log_read_only);
    snprintf(out_path, out_size, "/sdcard/data/%s", s_config.active_log_read_only);
    return ESP_OK;
}
