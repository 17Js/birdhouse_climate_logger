#include <stdio.h>
#include "esp_log.h"
#include "hardware_config.h"
#include "power_management.h"
#include "sensor_manager.h"
#include "sd_card_manager.h"
#include "rtc_manager.h"

static const char *TAG = "MAIN";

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

    // 3. Initialize SD Card
    if (sd_card_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize SD card!");
    }

    // 4. Initialize RTC first: it owns the shared I2C bus, and the
    //    sensors add themselves to that bus in sensor_mgmt_init().
    if (ds3231_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize RTC!");
    } else {
        // Factory-default DS3231s read 2000-xx-xx. Seed the clock once
        // from the build time so first-run logs are sane; replace with
        // a real time-set path before deployment.
        struct tm now = {0};
        if (ds3231_get_time(&now) == ESP_OK && now.tm_year == 100) {
            ESP_LOGW(TAG, "RTC at factory default (2000); setting from build time");
            set_rtc_from_build_time();
        }
    }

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