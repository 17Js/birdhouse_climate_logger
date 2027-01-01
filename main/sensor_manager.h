#ifndef SENSOR_MANAGER_H
#define SENSOR_MANAGER_H

#include "esp_err.h"

/* Each sensor is reported separately: they may be in different
 * places, so one sensor's readings don't stand in for the other's. */

/* SHT41: temperature + relative humidity only (no pressure). */
typedef struct {
    float temperature_c;
    float humidity_rh;
} sht41_data_t;

/* BME280: temperature, humidity, and pressure. */
typedef struct {
    float temperature_c;
    float humidity_rh;
    float pressure_pa;
} bme280_data_t;

typedef struct {
    sht41_data_t sht41;
    bme280_data_t bme280;
} sensor_data_t;

/* Written for any failed measurement (sensor or battery), so a
 * failed read can't be mistaken for a real value. */
#define LOG_FAIL_VALUE (-999.0f)

/* Datasheet typical accuracies, treated as 1-sigma uncertainties
 * for the weighted "fused" reading. Typical values, not guaranteed
 * maxima, so the fused value is a best estimate. */
#define SHT41_TEMP_SIGMA_C    0.2f
#define SHT41_HUMIDITY_SIGMA_RH 1.8f
#define BME280_TEMP_SIGMA_C   0.5f
#define BME280_HUMIDITY_SIGMA_RH 3.0f

/* CSV row (see sd_card_manager.c for the format string). A failed
 * sensor leaves its fields at the LOG_FAIL_VALUE sentinel. */
typedef struct {
    /* The DS3231 stores UTC; local time is derived from the
     * config timezone (DST-aware) at capture time. */
    char timestamp_utc[32];
    char timestamp_local[32];
    float sht41_temperature_c;
    float sht41_humidity_rh;
    float bme280_temperature_c;
    float bme280_humidity_rh;
    float bme280_pressure_pa;
    /* Weighted average of the two sensors, by the sigmas above.
     * Only one sensor OK: use that one. Both failed: sentinel.
     * Pressure is BME280-only, so it isn't fused. */
    float temperature_c;
    float humidity_rh;
    /* SHT41 minus BME280; sentinel when either sensor failed. */
    float temperature_delta_c;
    float humidity_delta_rh;
    float battery_voltage;
    /* 1 if the RTC couldn't be read and the timestamps are the
     * 1970-01-01 fallback. */
    bool timestamp_fallback;
} log_entry_t;

/* Must be called after ds3231_init(): the I2C bus is owned by
 * rtc_manager; this only adds the SHT41/BME280 devices to it. */
esp_err_t sensor_mgmt_init(void);

/* Remove sensor devices from the bus. Call before ds3231_deinit(). */
esp_err_t sensor_mgmt_deinit(void);

/* Read both sensors, plus battery voltage and the RTC timestamp,
 * into data and entry. A failed sensor leaves its fields at the
 * LOG_FAIL_VALUE sentinel instead of failing the whole read. */
esp_err_t sensor_mgmt_read_all(sensor_data_t *data, log_entry_t *entry);

#endif // SENSOR_MANAGER_H
