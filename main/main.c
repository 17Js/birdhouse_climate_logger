#include <stdio.h>
#include "esp_log.h"
#include "hardware_config.h"
#include "power_management.h"
#include "sensor_manager.h"
#include "sd_card_manager.h"
#include "rtc_manager.h"
#include "config_manager.h"

static const char *TAG = "MAIN";

#if SERIAL_TIME_PROMPT_ENABLED
/* Interactive RTC set over the serial terminal. The prompt stays
 * up (no timeout) and re-prompts on bad input, so there is always
 * enough time to type. Entry is LOCAL time (config timezone, DST
 * applied by mktime); the DS3231 is stored in UTC. */
static void maybe_set_time_from_serial(void) {
    if (ds3231_get_bus_handle() == NULL) return; /* RTC not up */
    for (;;) {
        struct tm utc_tm;
        if (ds3231_get_time(&utc_tm) == ESP_OK) {
            time_t epoch = utc_tm_to_epoch(&utc_tm);
            struct tm utc_out, local_out;
            char utc_str[32], local_str[32];
            if (gmtime_r(&epoch, &utc_out) != NULL && localtime_r(&epoch, &local_out) != NULL) {
                format_timestamp(&utc_out, utc_str, sizeof(utc_str));
                format_timestamp(&local_out, local_str, sizeof(local_str));
                printf("\n[Time] UTC: %s   Local: %s (%s)\n", utc_str, local_str, config_timezone_posix());
            }
        }
        printf("[Time] Type 't YYYY-MM-DD HH:MM:SS' (local) or 'q' to skip: ");
        fflush(stdout);
        char line[64];
        if (fgets(line, sizeof(line), stdin) == NULL) return;
        if (line[0] == 'q' || line[0] == 'Q') {
            ESP_LOGI(TAG, "Time set skipped");
            return;
        }
        if (line[0] != 't' && line[0] != 'T') {
            ESP_LOGW(TAG, "Unrecognized input '%s' -- try 't ...' or 'q'", line);
            continue;
        }
        int year, mon, day, hour, min, sec;
        if (sscanf(line + 1, "%d-%d-%d %d:%d:%d", &year, &mon, &day, &hour, &min, &sec) != 6 ||
            year < 2000 || year > 2099 || mon < 1 || mon > 12 || day < 1 || day > 31 ||
            hour > 23 || min > 59 || sec > 59) {
            ESP_LOGE(TAG, "Bad time format '%s' -- expected: t YYYY-MM-DD HH:MM:SS", line);
            continue; /* Re-prompt: do not give up on the first typo */
        }
        struct tm local_tm = {0};
        local_tm.tm_year = year - 1900;
        local_tm.tm_mon = mon - 1;
        local_tm.tm_mday = day;
        local_tm.tm_hour = hour;
        local_tm.tm_min = min;
        local_tm.tm_sec = sec;
        local_tm.tm_isdst = -1; /* Let tzset()/mktime decide DST */
        time_t epoch = mktime(&local_tm);
        if (epoch == (time_t)-1) {
            ESP_LOGE(TAG, "mktime rejected the local time");
            continue;
        }
        struct tm utc_out;
        if (gmtime_r(&epoch, &utc_out) == NULL) {
            ESP_LOGE(TAG, "gmtime_r failed converting local time to UTC");
            continue;
        }
        esp_err_t ret = ds3231_set_time(&utc_out);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "ds3231_set_time failed: %s", esp_err_to_name(ret));
            continue;
        }
        char utc_str[32];
        format_timestamp(&utc_out, utc_str, sizeof(utc_str));
        ESP_LOGI(TAG, "RTC set: local %04d-%02d-%02d %02d:%02d:%02d -> UTC %s",
                 year, mon, day, hour, min, sec, utc_str);
        return;
    }
}
#endif

void app_main(void)
{
    ESP_LOGI(TAG, "Starting Birdhouse Climate Logger Lifecycle Test...");

    // 1. Initialize Power Management
    if (power_mgmt_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize power management!");
        return;
    }

    // 2. Power On Load Rail
    if (power_rail_on() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to power on Load Rail!");
        return;
    }

    // 3. Initialize SD Card, then load config.json (applies the
    //    timezone) and write the extensionless identity files
    //    (software ID, hardware ID, software version) in the SD root.
    if (sd_card_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize SD card!");
    } else if (config_load() == ESP_OK) {
        config_ensure_identity_files();
        const app_config_t *cfg = config_get();
        ESP_LOGI(TAG, "Identity: SID=%s HID=%s version=%s interval=%lu s timezone=%s (%s)",
                 cfg->software_id, config_hardware_id(), config_software_version(),
                 (unsigned long)cfg->sample_interval_sec, cfg->timezone,
                 config_timezone_posix());
    }

    // 4. Initialize RTC first: it owns the shared I2C bus, and the
    //    sensors add themselves to that bus in sensor_mgmt_init().
    if (ds3231_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize RTC!");
    } else {
        // Factory-default DS3231s read 2000-xx-xx. Seed the clock once
        // from the build time (treated as UTC -- approximate until the
        // time is set properly via the serial prompt).
        struct tm now = {0};
        if (ds3231_get_time(&now) == ESP_OK && now.tm_year == 100) {
            ESP_LOGW(TAG, "RTC at factory default (2000); setting from build time");
            set_rtc_from_build_time();
        }
    }

#if SERIAL_TIME_PROMPT_ENABLED
    maybe_set_time_from_serial();
#endif

    if (sensor_mgmt_init() != ESP_OK) {
        ESP_LOGW(TAG, "Sensor init had failures; failed reads will log -999.00");
    }

    // 5. Perform Data Capture and Logging
    sensor_data_t sensor_data = {0};
    log_entry_t log_entry = {0};

    if (sensor_mgmt_read_all(&sensor_data, &log_entry) == ESP_OK) {
        // 6. Log to SD Card
        if (sd_card_write_entry(&log_entry) != ESP_OK) {
            ESP_LOGE(TAG, "Failed to write to SD card!");
        }
    } else {
        ESP_LOGE(TAG, "Failed to read sensor data!");
    }

    // 7. Power Down: tear buses down first, then drop the rail (which
    //    also drops all rail pins to high-Z with pull-ups disabled).
    sd_card_deinit();
    sensor_mgmt_deinit();
    ds3231_deinit();
    power_rail_off();

    ESP_LOGI(TAG, "Lifecycle cycle complete. Entering Deep Sleep (Simulated).");
}