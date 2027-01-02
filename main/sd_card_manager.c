#include "sd_card_manager.h"
#include "config_manager.h"
#include "power_management.h" /* status_led_pattern() */
#include "hardware_config.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "driver/sdspi_host.h"
#include "driver/spi_master.h"
#include "driver/gpio.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

static const char *TAG = "SD_CARD";

static const char *MOUNT_POINT = "/sdcard";
/* Data CSVs live in /sdcard/data (error/warning logs are in
 * /sdcard/logs, written by event_log.c). */
static const char *DATA_DIR = "/sdcard/data";
/* Log file naming (see config_resolve_active_log): a custom_log_name
 * if set, else <card_id>_v<version>_YYYYMMDD_HHMMSS_HID.csv --
 * minted on power-on (when new_log_on_poweron is set), appended to
 * on every other wake (deep-sleep timer wakes and simulated
 * deep-sleep restarts alike). */

static sdmmc_card_t *s_card;

/* tools/analyze.py, embedded at build time (EMBED_TXTFILES in
 * main/CMakeLists.txt). The linker exposes it as byte arrays. */
extern const uint8_t _binary_analyze_py_start[] asm("_binary_analyze_py_start");
extern const uint8_t _binary_analyze_py_end[] asm("_binary_analyze_py_end");

/* Sole owner of the SPI bus. The SD driver attaches its own device via
 * esp_vfs_fat_sdspi_mount(), so this module must NOT add an SPI device
 * itself (and sensor_manager.c must not initialize the bus either). */
esp_err_t sd_card_init(void) {
    esp_err_t ret;
    ESP_LOGI(TAG, "Initializing SD card via SPI...");

    spi_bus_config_t bus_cfg = {
        .mosi_io_num = GPIO_SD_MOSI_PIN,
        .miso_io_num = GPIO_SD_MISO_PIN,
        .sclk_io_num = GPIO_SD_SCK_PIN,
        .quadwp_io_num = GPIO_NUM_NC,
        .quadhd_io_num = GPIO_NUM_NC,
    };
    ret = spi_bus_initialize(SPI2_HOST, &bus_cfg, SDSPI_DEFAULT_DMA);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_initialize failed: %s", esp_err_to_name(ret));
        return ret;
    }

    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    sdspi_device_config_t slot = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot.gpio_cs = GPIO_SD_CS_PIN;

    esp_vfs_fat_mount_config_t mount_cfg = {
        .max_files = 4,
        .format_if_mount_failed = false,
        .allocation_unit_size = 16 * 1024,
    };

    ret = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &host, &slot, &mount_cfg, &s_card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_vfs_fat_sdspi_mount failed: %s", esp_err_to_name(ret));
        spi_bus_free(SPI2_HOST);
        return ret;
    }

    ESP_LOGI(TAG, "SD card mounted at %s (max freq %lu kHz)", MOUNT_POINT,
             (unsigned long)s_card->max_freq_khz);
    return ESP_OK;
}

bool sd_card_is_mounted(void) {
    return s_card != NULL;
}

const sdmmc_card_t *sd_card_get_card(void) {
    return s_card;
}

esp_err_t sd_card_ensure_analysis_script(void) {
    const char *path = "/sdcard/data/analyze.py";
    size_t embedded_len = (size_t)(_binary_analyze_py_end - _binary_analyze_py_start);
    /* EMBED_TXTFILES appends a terminating NUL after the file bytes
     * (so the symbol can be used as a C string). Writing it verbatim
     * left a stray NUL at the end of the on-card copy, which Python
     * rejected. Strip trailing NULs before comparing/writing. */
    while (embedded_len > 0 && _binary_analyze_py_start[embedded_len - 1] == '\0') {
        embedded_len--;
    }
    struct stat st;
    if (stat(path, &st) == 0 && (size_t)st.st_size == embedded_len) {
        FILE *f = fopen(path, "r");
        if (f != NULL) {
            bool same = true;
            for (size_t i = 0; i < embedded_len; i++) {
                if (fgetc(f) != _binary_analyze_py_start[i]) { same = false; break; }
            }
            fclose(f);
            if (same) return ESP_OK; /* Already current: no SD wear */
        }
    }
    FILE *f = fopen(path, "w");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open %s for writing (errno %d)", path, errno);
        return ESP_FAIL;
    }
    size_t written = fwrite(_binary_analyze_py_start, 1, embedded_len, f);
    if (written != embedded_len || fflush(f) != 0) {
        ESP_LOGE(TAG, "Failed to write %s (%zu/%zu bytes)", path, written, embedded_len);
        fclose(f);
        return ESP_FAIL;
    }
    fclose(f);
    ESP_LOGI(TAG, "Updated %s (%zu bytes)", path, embedded_len);
    return ESP_OK;
}

/* Unit conversion at CSV-write time only: the log_entry_t stays
 * canonical (deg C, Pa) so fusion/deltas are computed in deg C.
 * The LOG_FAIL_VALUE sentinel passes through unconverted. */
static bool units_are_fahrenheit(void) {
    return strcmp(config_temperature_unit(), "fahrenheit") == 0;
}
static const char *temp_suffix(void) { return units_are_fahrenheit() ? "_f" : "_c"; }
static float temp_convert(float c) { return units_are_fahrenheit() ? c * 9.0f / 5.0f + 32.0f : c; }
static float temp_delta_convert(float dc) { return units_are_fahrenheit() ? dc * 9.0f / 5.0f : dc; }
/* Returns the Pa->unit divisor; sets the column suffix and the
 * number of decimals (atm needs 4: 0.01 atm is 10 hPa; Pa is an
 * integer). Unknown values fall back to hPa. */
static float pressure_divisor(int *decimals, const char **suffix) {
    const char *u = config_pressure_unit();
    if (strcmp(u, "kpa") == 0) { *decimals = 2; *suffix = "_kpa"; return 1000.0f; }
    if (strcmp(u, "atm") == 0) { *decimals = 4; *suffix = "_atm"; return 101325.0f; }
    if (strcmp(u, "pa") == 0)  { *decimals = 0; *suffix = "_pa";  return 1.0f; }
    *decimals = 2; *suffix = "_hpa"; return 100.0f;
}
static float pressure_convert(float pa, float divisor) {
    return pa == LOG_FAIL_VALUE ? pa : pa / divisor;
}

esp_err_t sd_card_write_entry(const log_entry_t *entry) {
    char log_path[256];
    /* Only a true power-on mints a new log (when new_log_on_poweron
     * is set); every other wake appends. Reset reason, not wake
     * cause, is the discriminator: a deep-sleep timer wake reports
     * ESP_RST_DEEPSLEEP and a simulated deep-sleep restart reports
     * ESP_RST_SW, while only a fresh power-on reports
     * ESP_RST_POWERON. Testing the wake cause instead mistook every
     * simulated cycle for a power-on and minted a file per cycle. */
    bool is_power_on = (esp_reset_reason() == ESP_RST_POWERON);
    if (config_resolve_active_log(entry->timestamp_utc, is_power_on, log_path, sizeof(log_path)) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to resolve active log path");
        return ESP_FAIL;
    }
    if (mkdir(DATA_DIR, 0777) != 0 && errno != EEXIST) {
        ESP_LOGE(TAG, "Failed to create %s: errno %d", DATA_DIR, errno);
        return ESP_FAIL;
    }
    /* Drop a fresh copy of the analysis script next to the logs
     * (no-op when already current). Failure here must not lose a
     * sample, so only warn. */
    if (sd_card_ensure_analysis_script() != ESP_OK) {
        ESP_LOGW(TAG, "Could not update %s/analyze.py (continuing)", DATA_DIR);
    }
    /* timestamp_mode selects the timestamp column(s): "both" (default)
     * writes UTC + local, "utc" only UTC, "local" only local. The
     * basis is recorded in a '#' comment line at the top of each new
     * file so the file is self-describing. */
    const char *mode = config_timestamp_mode();
    bool want_utc = (strcmp(mode, "local") != 0);
    bool want_local = (strcmp(mode, "utc") != 0);
    /* Header + comment go in only when the file is new/empty: each
     * file is minted fresh per power-on, so this runs once per file. */
    struct stat st;
    bool is_new = (stat(log_path, &st) != 0) || st.st_size == 0;
    FILE *f = fopen(log_path, "a");
    if (f == NULL) {
        ESP_LOGE(TAG, "Failed to open %s for writing", log_path);
        return ESP_FAIL;
    }
    /* sensor_columns selects the temperature/humidity columns:
     * "both" (default) writes both sensors' columns, "sht41" /
     * "bme280" write only that sensor, and "fused" writes the
     * single inverse-variance weighted pair. Pressure is
     * BME280-only: written for "both"/"bme280"/"fused", omitted
     * for "sht41". include_deltas appends the SHT41-minus-BME280
     * deltas after the sensor columns, independently of the above. */
    const char *sc = config_sensor_columns();
    bool want_sht41 = (strcmp(sc, "both") == 0 || strcmp(sc, "sht41") == 0);
    bool want_bme = (strcmp(sc, "both") == 0 || strcmp(sc, "bme280") == 0);
    bool want_fused = (strcmp(sc, "fused") == 0);
    bool want_deltas = config_include_deltas();

    /* Append one column (header name / string / %.2f float / int)
     * to buf, comma-separated. Keeps header and row in lockstep
     * for every timestamp_mode x sensor_columns x include_deltas
     * combination without duplicated format strings. */
    char header[512] = "";
    char row[512] = "";
    /* Separate first-column flags for header and row: a shared flag
     * prepended "," to every data row (header append cleared it first),
     * shifting every column by one for CSV consumers. */
    bool first_header = true;
    bool first_row = true;
    #define APPEND_H(...) do { if (!first_header) strncat(header, ",", sizeof(header) - strlen(header) - 1); \
        snprintf(header + strlen(header), sizeof(header) - strlen(header), __VA_ARGS__); first_header = false; } while (0)
    #define APPEND_R(...) do { if (!first_row) strncat(row, ",", sizeof(row) - strlen(row) - 1); \
        snprintf(row + strlen(row), sizeof(row) - strlen(row), __VA_ARGS__); first_row = false; } while (0)
    if (want_utc)   { APPEND_H( "timestamp_utc");   APPEND_R( "%s", entry->timestamp_utc); }
    if (want_local) { APPEND_H( "timestamp_local"); APPEND_R( "%s", entry->timestamp_local); }
    /* Column suffixes and values follow config.temperature_unit /
     * config.pressure_unit; header and row are built from the
     * same converted values, so they can never disagree. */
    int p_decimals; const char *p_suffix;
    float p_divisor = pressure_divisor(&p_decimals, &p_suffix);
    char p_fmt[8];
    snprintf(p_fmt, sizeof(p_fmt), "%%.%df", p_decimals);
    char col[64];
    if (want_sht41) {
        snprintf(col, sizeof(col), "sht41_temperature%s", temp_suffix());
        APPEND_H( "%s", col); APPEND_R( "%.2f", temp_convert(entry->sht41_temperature_c));
        APPEND_H( "sht41_humidity_rh");    APPEND_R( "%.2f", entry->sht41_humidity_rh);
    }
    if (want_bme) {
        snprintf(col, sizeof(col), "bme280_temperature%s", temp_suffix());
        APPEND_H( "%s", col); APPEND_R( "%.2f", temp_convert(entry->bme280_temperature_c));
        APPEND_H( "bme280_humidity_rh");    APPEND_R( "%.2f", entry->bme280_humidity_rh);
        snprintf(col, sizeof(col), "bme280_pressure%s", p_suffix);
        APPEND_H( "%s", col); APPEND_R( p_fmt, pressure_convert(entry->bme280_pressure_pa, p_divisor));
    }
    if (want_fused) {
        snprintf(col, sizeof(col), "temperature%s", temp_suffix());
        APPEND_H( "%s", col); APPEND_R( "%.2f", temp_convert(entry->temperature_c));
        APPEND_H( "humidity_rh");          APPEND_R( "%.2f", entry->humidity_rh);
        snprintf(col, sizeof(col), "bme280_pressure%s", p_suffix);
        APPEND_H( "%s", col); APPEND_R( p_fmt, pressure_convert(entry->bme280_pressure_pa, p_divisor));
    }
    if (want_deltas) {
        snprintf(col, sizeof(col), "temperature_delta%s", temp_suffix());
        APPEND_H( "%s", col); APPEND_R( "%.2f", temp_delta_convert(entry->temperature_delta_c));
        APPEND_H( "humidity_delta_rh");   APPEND_R( "%.2f", entry->humidity_delta_rh);
    }
    APPEND_H( "battery_voltage");   APPEND_R( "%.2f", entry->battery_voltage);
    APPEND_H( "timestamp_fallback"); APPEND_R( "%d", entry->timestamp_fallback ? 1 : 0);
    #undef APPEND_H
    #undef APPEND_R

    if (is_new) {
        if (want_utc && want_local) {
            fprintf(f, "# Birdhouse Climate Logger | timestamps: utc+local (%s / %s) | firmware v%s | %s",
                    config_get()->timezone, config_timezone_posix(),
                    config_firmware_version(), config_hardware_id());
        } else if (want_utc) {
            fprintf(f, "# Birdhouse Climate Logger | timestamps: utc | firmware v%s | %s",
                    config_firmware_version(), config_hardware_id());
        } else {
            fprintf(f, "# Birdhouse Climate Logger | timestamps: local (%s / %s) | firmware v%s | %s",
                    config_get()->timezone, config_timezone_posix(),
                    config_firmware_version(), config_hardware_id());
        }
        fprintf(f, " | sensors: %s | units: temperature=%s, pressure=%s", sc,
                config_temperature_unit(), config_pressure_unit());
        if (want_fused) {
            fprintf(f, " (fused: inverse-variance weighted, SHT41 sigma %.1f C/%.1f %%RH, BME280 sigma %.1f C/%.1f %%RH)",
                    (double)SHT41_TEMP_SIGMA_C, (double)SHT41_HUMIDITY_SIGMA_RH,
                    (double)BME280_TEMP_SIGMA_C, (double)BME280_HUMIDITY_SIGMA_RH);
        }
        if (want_deltas) fprintf(f, " | deltas: sht41-bme280");
        fputc('\n', f);
        fprintf(f, "%s\n", header);
    }
    /* Failed measurements are LOG_FAIL_VALUE (-999.00); deltas and
     * the fused pair fall back to the sentinel when their inputs
     * are unavailable. */
    if (fprintf(f, "%s\n", row) < 0) {
        ESP_LOGE(TAG, "Failed to write log entry");
        fclose(f);
        return ESP_FAIL;
    }
    /* Burst logging: commit and close on every entry so a deep-sleep /
     * power cut cannot leave a half-written record behind. */
    fflush(f);
    fclose(f);
    if (is_new) {
        /* Header was just written: this wake minted a fresh log
         * file rather than appending to the current one. */
        status_led_pattern(STATUS_LED_NEW_LOG);
    }
    return ESP_OK;
}

esp_err_t sd_card_deinit(void) {
    if (s_card == NULL) {
        return ESP_OK; /* Never mounted */
    }
    ESP_LOGI(TAG, "Unmounting SD card...");
    esp_err_t ret = esp_vfs_fat_sdcard_unmount(MOUNT_POINT, s_card);
    s_card = NULL;
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_vfs_fat_sdcard_unmount failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = spi_bus_free(SPI2_HOST);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "spi_bus_free failed: %s", esp_err_to_name(ret));
        return ret;
    }
    /* The SD-SPI driver's deinit_slot() already returns CS to a
     * high-Z input with pull-ups off (re-configuring it here only
     * triggers GPIO conflict warnings). Belt and braces: explicitly
     * disable pull-ups/pull-downs on all four SPI lines. */
    const gpio_num_t spi_pins[] = { GPIO_SD_MOSI_PIN, GPIO_SD_MISO_PIN,
                                    GPIO_SD_SCK_PIN, GPIO_SD_CS_PIN };
    for (size_t i = 0; i < sizeof(spi_pins) / sizeof(spi_pins[0]); i++) {
        gpio_pullup_dis(spi_pins[i]);
        gpio_pulldown_dis(spi_pins[i]);
    }
    ESP_LOGI(TAG, "SD card deinitialized.");
    return ESP_OK;
}
