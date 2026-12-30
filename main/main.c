#include <stdio.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "hardware_config.h"
#include "power_management.h"
#include "sensor_manager.h"
#include "sd_card_manager.h"
#include "rtc_manager.h"
#include "config_manager.h"
#include "event_log.h"
#include "debug_console.h"
#include "ota_manager.h"
#include "esp_sleep.h"
#include "esp_system.h"
#include "driver/gpio.h"

static const char *TAG = "MAIN";

/* Power down every peripheral, then enter deep sleep for the
 * configured sample interval. All deinits are idempotent and
 * null-guarded, so this is safe from any point in app_main(),
 * including init-failure paths -- a failed wake retries on the
 * next interval instead of leaving the device powered. The rail
 * pins are already high-Z with pull-ups disabled by
 * power_rail_off(), and the default sleep GPIO configuration
 * isolates all pins, so nothing back-feeds the dead load rail.
 * Does not return. */
static void __attribute__((__noreturn__)) shutdown_and_sleep(void) {
    sd_card_deinit();
    sensor_mgmt_deinit();
    ds3231_deinit();
    power_rail_off();

    /* Programming window: stay awake (USB port up) for
     * awake_hold_sec before sleeping, so flashing/monitoring does
     * not have to race a sub-second wake. 0 = sleep immediately. */
    uint32_t hold_sec = config_awake_hold_sec();
    if (hold_sec > 0) {
        ESP_LOGI(TAG, "Holding awake for %lu s (awake_hold_sec) before deep sleep",
                 (unsigned long)hold_sec);
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(hold_sec * 1000U));
    }

    double minutes = config_sample_interval_min();
    if (!(minutes > 0)) { /* config never loaded / invalid */
        minutes = DEEP_SLEEP_DURATION_MIN;
    }
    uint64_t duration_us = (uint64_t)(minutes * 60.0 * 1.0e6 + 0.5);
    if (config_simulated_deep_sleep()) {
        /* Simulated deep sleep (config.simulated_deep_sleep): stay
         * awake for the sample interval with the USB port up, then
         * software-reset, so flashing/monitoring never races a
         * wake window. The reset re-runs app_main() as a fresh
         * cycle (wake_causes == 0, i.e. a power-on), so the
         * pending-verify check-in still works across the reset.
         * Power draw is real -- this is a debugging aid only. */
        ESP_LOGI(TAG, "Lifecycle cycle complete. Simulated deep sleep for %g min (%llu us): staying awake, then software reset",
                 minutes, (unsigned long long)duration_us);
        fflush(stdout);
        vTaskDelay(pdMS_TO_TICKS(duration_us / 1000U));
        esp_restart(); /* noreturn: re-runs app_main() as a fresh cycle */
    }
    ESP_LOGI(TAG, "Lifecycle cycle complete. Deep sleep for %g min (%llu us)",
             minutes, (unsigned long long)duration_us);
    fflush(stdout);
    esp_sleep_enable_timer_wakeup(duration_us);
    esp_deep_sleep_start();
}

#if SERIAL_TIME_PROMPT_ENABLED
/* Read one line from the USB Serial/JTAG console, retrying on
 * spurious EOF. The first read after a reset can return EOF (or a
 * garbage byte from the reset) instead of blocking; fgets() then
 * made the prompt skip itself in ~10 ms. getchar() EOF is
 * transient here, so keep waiting until a newline arrives. */
static bool read_line_blocking(char *out, size_t out_size) {
    size_t n = 0;
    for (;;) {
        int c = getchar();
        if (c == EOF) {
            vTaskDelay(pdMS_TO_TICKS(10));
            continue;
        }
        if (c == '\n') {
            out[n] = '\0';
            return true;
        }
        if (c == '\r' || n + 1 >= out_size) {
            continue;
        }
        out[n++] = (char)c;
    }
}

/* Interactive RTC set over the serial terminal. The prompt stays
 * up (no timeout) and re-prompts on bad input, so there is always
 * enough time to type. Entry is LOCAL time (config timezone, DST
 * applied by mktime); the DS3231 is stored in UTC. */
static void maybe_set_time_from_serial(void) {
    if (ds3231_get_bus_handle() == NULL) return; /* RTC not up */
    if (!config_wait_for_time_sync()) {
        ESP_LOGI(TAG, "wait_for_time_sync=false; skipping time prompt");
        return;
    }
    ESP_LOGI(TAG, "wait_for_time_sync=true; waiting for time update");
    /* stdin is the native USB Serial/JTAG console (see
     * sdkconfig.defaults), so the blocking read below waits for
     * the user to type instead of returning immediately. */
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
        printf("[Time] 't YYYY-MM-DD HH:MM:SS' (local) | 'q' skip (keep wait) | 'c' clear wait flag: ");
        fflush(stdout);
        char line[64];
        (void)read_line_blocking(line, sizeof(line));
        if (line[0] == 'q' || line[0] == 'Q') {
            /* Bypass only: leave wait_for_time_sync=true so the
             * prompt returns next boot. */
            ESP_LOGI(TAG, "Time set skipped (wait_for_time_sync unchanged)");
            return;
        }
        if (line[0] == 'c' || line[0] == 'C') {
            /* Clear the request without setting the time. This is
             * the only non-timestamp way the flag is changed. */
            if (config_set_wait_for_time_sync(false) == ESP_OK) {
                ESP_LOGI(TAG, "wait_for_time_sync cleared in config.json (time unchanged)");
            } else {
                ESP_LOGW(TAG, "wait_for_time_sync cleared in RAM only; config_save failed");
            }
            return;
        }
        if (line[0] != 't' && line[0] != 'T') {
            ESP_LOGW(TAG, "Unrecognized input '%s' -- try 't ...', 'q', or 'c'", line);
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
        /* Flip the request off and persist it, so later boots skip
         * the prompt. The flag is only ever cleared here (timestamp
         * set) or by 'c' above; 'q'/bad input leave it set. */
        if (config_set_wait_for_time_sync(false) == ESP_OK) {
            ESP_LOGI(TAG, "wait_for_time_sync cleared in config.json");
        }
        return;
    }
}
#endif

void app_main(void)
{
    uint32_t wake_causes = esp_sleep_get_wakeup_causes();
    ESP_LOGI(TAG, "Starting Birdhouse Climate Logger (wakeup causes: 0x%lx)",
             (unsigned long)wake_causes);
    if (wake_causes & (1ULL << ESP_SLEEP_WAKEUP_TIMER)) {
        ESP_LOGI(TAG, "Woke from deep-sleep timer");
    }
    ota_manager_init();

    // 1. Initialize Power Management
    if (power_mgmt_init() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to initialize power management!");
        shutdown_and_sleep();
    }

    // 1b. SD-write disable switch: checked as soon as possible,
    //     BEFORE the load rail is powered. While it is high, the
    //     device parks here with the LED (GPIO 8, driven directly
    //     by the ESP32, not the load rail) lit -- no load rail, no
    //     SD mount, no writes of any kind, and no deep sleep. It
    //     polls the switch and only resumes the normal cycle once
    //     the switch goes low again, so the card can be removed
    //     and left out for as long as needed. Trade-off: the chip
    //     stays awake (and draws current) until the switch is
    //     released, instead of deep-sleeping between re-checks.
    ESP_LOGI(TAG, "SD-disable switch GPIO %d level = %d (%s)", GPIO_SD_DISABLE_PIN, gpio_get_level(GPIO_SD_DISABLE_PIN), sd_write_disabled() ? "DISABLED" : "enabled");
    if (sd_write_disabled()) {
        status_led_set(true);
        ESP_LOGI(TAG, "SD writes disabled (GPIO %d high); LED on (GPIO %d readback=%d), parking awake -- no load rail / SD card until GPIO %d goes low",
                 GPIO_SD_DISABLE_PIN, GPIO_STATUS_LED_PIN, gpio_get_level(GPIO_STATUS_LED_PIN), GPIO_SD_DISABLE_PIN);
        fflush(stdout);
        while (sd_write_disabled()) {
            vTaskDelay(pdMS_TO_TICKS(100));
        }
        status_led_set(false);
        ESP_LOGI(TAG, "SD-disable switch released (GPIO %d low); resuming normal cycle", GPIO_SD_DISABLE_PIN);
        fflush(stdout);
    }

    // 2. Power On Load Rail
    if (power_rail_on() != ESP_OK) {
        ESP_LOGE(TAG, "Failed to power on Load Rail!");
        shutdown_and_sleep();
    }

    // 3. Initialize SD Card, then load config.json (which applies
    //    the timezone). Identity files are written later, after the
    //    system clock has been synced from the RTC, so their FAT
    //    metadata timestamps are real instead of 1980.
    /* SD mount with retries: a card that is still settling (or a
     * transient SPI glitch) should not cost a whole sample. Up to
     * 3 attempts, 2 s apart. sd_card_init() frees the SPI bus on
     * failure, so re-calling it is safe. */
    bool sd_ok = false;
    for (int attempt = 1; attempt <= 3 && !sd_ok; attempt++) {
        sd_ok = sd_card_init() == ESP_OK;
        if (!sd_ok && attempt < 3) {
            ESP_LOGW(TAG, "SD card init attempt %d failed; retrying in 2 s", attempt);
            vTaskDelay(pdMS_TO_TICKS(2000));
        }
    }
    // 2b. Battery shutoff: now that the card is mounted (mounting
    //     itself writes nothing) but BEFORE config_load() -- which
    //     can write a fresh default config.json -- check the
    //     battery. Below min_battery_voltage the regulator can
    //     sag under SD load and a write could tear a sector, so
    //     abandon the cycle without writing anything at all: no
    //     config, identity, data, analyze.py, or error-log writes.
    //     An unreadable ADC (LOG_FAIL_VALUE) is treated as too low:
    //     fail safe. Uses config_peek_min_battery_voltage() (raw
    //     key read, no side effects) so the configured threshold
    //     -- including 0 to disable -- is honoured; it is
    //     re-checked against the loaded threshold before the data
    //     write below.
    if (sd_ok) {
        float v = read_battery_voltage();
        float min_v = config_peek_min_battery_voltage();
        if (min_v > 0 && (v <= LOG_FAIL_VALUE || v < min_v)) {
            ESP_LOGW(TAG, "Battery %.2f V below shutoff threshold %.2f V (or unreadable); skipping cycle, no SD writes", v, min_v);
            fflush(stdout);
            shutdown_and_sleep();
        }
    }

    bool config_ok = false;
    if (!sd_ok) {
        /* No card: config cannot be read, so config_sd_fail_hold_sec()
         * is the built-in default (10 s). Stay awake that long with
         * the USB port up so the board can always be flashed/reset
         * even when it cannot mount a card. */
        uint32_t fail_hold = config_sd_fail_hold_sec();
        ESP_LOGE(TAG, "Failed to initialize SD card after 3 attempts; holding awake %lu s before deep sleep (sd_fail_hold_sec)",
                 (unsigned long)fail_hold);
        if (fail_hold > 0) {
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(fail_hold * 1000U));
        }
        ESP_LOGW(TAG, "No SD card: config.json (incl. wait_for_time_sync and log levels) cannot be read or cleared until the card is present");
        /* No card: there is nothing to log to and no config to
         * act on. Sleep now instead of wasting a full sensor
         * cycle on a write that config_resolve_active_log() can
         * only reject. */
        shutdown_and_sleep();
    } else if (config_load() == ESP_OK) {
        config_ok = true;
        const app_config_t *cfg = config_get();
        ESP_LOGI(TAG, "Identity: FID=%s HID=%s version=%s interval=%g min timezone=%s (%s)",
                 cfg->firmware_id, config_hardware_id(), config_firmware_version(),
                 cfg->sample_interval_min, cfg->timezone,
                 config_timezone_posix());
        /* SD firmware update: needs the card + config only, so
         * run it before the sensor phase. When it installs, go
         * straight to deep sleep -- the bootloader boots the new
         * partition (pending verify) on the next wake. */
        if (ota_manager_maybe_update()) {
            shutdown_and_sleep();
        }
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
        // FATFS stamps file metadata from time(), which is epoch 0
        // until synced -- without this every file shows 1980.
        ds3231_sync_system_time();
    }

    /* Install the error-log hook now that the system clock is
     * synced from the RTC (so entry timestamps are real) and
     * config levels are applied. No file is created yet -- the
     * single /sdcard/logs/errors_v<version>_<HID>.log appears on the first
     * qualifying event. Events before this point were buffered
     * in RAM. */
    if (sd_ok && config_ok) {
        event_log_init();
    }

    // 4b. Write the extensionless identity files (firmware ID,
    //     hardware ID, firmware version) in the SD root BEFORE the
    //     time-set prompt: the prompt blocks indefinitely when
    //     wait_for_time_sync=true, and writing identity files after
    //     it meant a card inspected while waiting still showed the
    //     old, un-underscored Card_ID_* file from a previous build.
    //     The clock is already synced above, so metadata timestamps
    //     are real.
    if (sd_ok && config_ok) {
        config_ensure_identity_files();
    }

#if SERIAL_TIME_PROMPT_ENABLED
    maybe_set_time_from_serial();
    // The prompt may have just set a new RTC time; re-sync so file
    // metadata written below uses it.
    ds3231_sync_system_time();
#endif

    if (sensor_mgmt_init() != ESP_OK) {
        ESP_LOGW(TAG, "Sensor init had failures; failed reads will log -999.00");
    }

    // 5. Perform Data Capture and Logging
    sensor_data_t sensor_data = {0};
    log_entry_t log_entry = {0};

    if (sensor_mgmt_read_all(&sensor_data, &log_entry) != ESP_OK) {
        /* Both sensors failed (entry is still populated with
         * sentinels, battery and timestamp). Warn, but still
         * attempt the write below so the failed cycle is logged
         * rather than silently dropped. */
        ESP_LOGW(TAG, "All sensors failed; logging sentinel row");
    }
    bool cycle_written = false;
    {
        /* 6. Log to SD Card -- but only if the battery, measured
         * under load moments ago, still clears the loaded
         * threshold. A sag below it now means the regulator may
         * fail mid-write, so drop this sample rather than risk
         * corrupting the card. */
        float min_v = config_min_battery_voltage();
        if (min_v > 0 && (log_entry.battery_voltage <= LOG_FAIL_VALUE || log_entry.battery_voltage < min_v)) {
            ESP_LOGW(TAG, "Battery %.2f V below shutoff threshold %.2f V under load; skipping SD write", log_entry.battery_voltage, min_v);
        } else {
            cycle_written = sd_card_write_entry(&log_entry) == ESP_OK;
            if (!cycle_written) ESP_LOGE(TAG, "Failed to write to SD card!");
        }
    }
    /* 6a. SD-update check-in: a freshly installed firmware
     * confirms itself only after a successful data cycle. If
     * this wake wrote nothing, the bootloader rolls back on
     * the next reset. */
    ota_manager_check_in(cycle_written);

    /* 6b. Optional interactive debug console (config.debug_console):
     * blocks with the SD card mounted and the load rail on until
     * 'q', so the file tree/config can be inspected over USB
     * without racing the sleep cycle. */
    if (sd_ok && config_ok && config_debug_console()) {
        debug_console_run();
    }

    // 7. Power down and deep sleep for the sample interval.
    shutdown_and_sleep();
}