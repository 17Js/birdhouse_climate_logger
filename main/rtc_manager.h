#ifndef RTC_MANAGER_H
#define RTC_MANAGER_H

#include "esp_err.h"
#include "driver/i2c_master.h"
#include <stddef.h>
#include <time.h>

/**
 * @brief Initializes the DS3231 RTC via I2C.
 * 
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t ds3231_init(void);

/**
 * @brief Accessor for the shared I2C bus owned by rtc_manager.
 * Other I2C devices (SHT41, BME280) add themselves with
 * i2c_master_bus_add_device() instead of creating a second bus.
 * @return Bus handle, or NULL if ds3231_init() has not succeeded.
 */
i2c_master_bus_handle_t ds3231_get_bus_handle(void);

/**
 * @brief Gets the current time from the DS3231.
 * 
 * @param tm Pointer to a tm struct to be populated.
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t ds3231_get_time(struct tm *tm);

/**
 * @brief Sets the DS3231 time. (Used for initial setup)
 * 
 * @param tm Pointer to a tm struct containing the desired time.
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t ds3231_set_time(const struct tm *tm);

/* The DS3231 stores UTC. Convert a UTC struct tm to a Unix epoch
 * (days-from-civil algorithm; no dependence on the TZ setting). */
time_t utc_tm_to_epoch(const struct tm *utc_tm);

/* Format a struct tm as "YYYY-MM-DD HH:MM:SS". */
void format_timestamp(const struct tm *tm, char *out, size_t out_size);

/* One-shot convenience: set the RTC from __DATE__/__TIME__ at compile
 * time. main() only calls this when the RTC still reads factory year
 * 2000, so it does not clobber a clock that has been set for real. */
esp_err_t set_rtc_from_build_time(void);

/* Sync the ESP-IDF system clock (time()/settimeofday) from the
 * DS3231's UTC time. FATFS stamps file metadata (created/modified)
 * from time(), which is epoch 0 -- hence 1980-01-01 on the card --
 * until this is called. The CSV rows do not need it (they read the
 * RTC directly), but every SD write should happen after a sync. */
esp_err_t ds3231_sync_system_time(void);

/**
 * @brief Tears down the DS3231 device and the shared I2C bus.
 * Call before powering off the load rail.
 *
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t ds3231_deinit(void);

#endif // RTC_MANAGER_H
