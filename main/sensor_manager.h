#ifndef SENSOR_MANAGER_H
#define SENSOR_MANAGER_H

#include "esp_err.h"

/* Kept per-sensor, never merged: the two sensors may be in different
 * locations, so one sensor's temperature/humidity must not stand in
 * for the other's. */

/* SHT41: temperature + relative humidity only (no pressure). */
typedef struct {
    float temperature_c;
    float humidity_rh;
} sht41_data_t;

/* BME280: temperature + relative humidity + pressure. Humidity
 * oversampling must be enabled in the ctrl_hum register (0xF2),
 * or adc_H stays at the 0x8000 "no measurement" sentinel. */
typedef struct {
    float temperature_c;
    float humidity_rh;
    float pressure_hpa;
} bme280_data_t;

typedef struct {
    sht41_data_t sht41;
    bme280_data_t bme280;
} sensor_data_t;

/* Single shared sentinel for every failed measurement (sensor or
 * battery), so a failed read is distinguishable from a real value
 * in the CSV. Do not invent per-module sentinels. */
#define LOG_FAIL_VALUE (-999.0f)

/* Datasheet typical accuracies, used as 1-sigma uncertainties for
 * the inverse-variance fusion in sensor_mgmt_read_all() (the
 * "most likely" value is the uncertainty-weighted mean; the
 * fused sigma is 1/sqrt(sum(1/sigma^2)) -- 0.19 C / 1.52 %RH).
 * SHT41: Sensirion SHT4x datasheet, typ. +-0.2 C and +-1.8 %RH.
 * BME280: Bosch BST-BME280-DS001, +-0.5 C (0..65 C full accuracy)
 * and +-3 %RH (20..80 %RH, 25 C). These are typical values under
 * those conditions, not guaranteed maxima -- treat the fused
 * value as a best estimate, not a calibrated truth. */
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
    float bme280_pressure_hpa;
    /* Fused (calibrated) temperature/humidity: inverse-variance
     * weighted mean of the two sensors by the sigmas above. If
     * only one sensor read OK, the fused value is that sensor's;
     * if both failed, the sentinel. Written only when
     * sensor_columns is "fused". Pressure has no SHT41
     * counterpart, so it is never fused. */
    float temperature_c;
    float humidity_rh;
    /* Signed differences, SHT41 minus BME280. Written only when
     * include_deltas is true; sentinel when either sensor failed. */
    float temperature_delta_c;
    float humidity_delta_rh;
    float battery_voltage;
    /* 1 if the RTC could not be read and both timestamps are the
     * 1970-01-01 fallback; 0 otherwise. */
    bool timestamp_fallback;
} log_entry_t;

/* Must be called after ds3231_init(): the I2C bus is owned by
 * rtc_manager; this only adds the SHT41/BME280 devices to it. */
esp_err_t sensor_mgmt_init(void);

/* Remove sensor devices from the bus. Call before ds3231_deinit(). */
esp_err_t sensor_mgmt_deinit(void);

/**
 * @brief Reads all available data from both sensors.
 *
 * @param data Pointer to struct to store per-sensor data.
 * @param entry Pointer to struct to store full log entry (with timestamp and battery).
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t sensor_mgmt_read_all(sensor_data_t *data, log_entry_t *entry);

#endif // SENSOR_MANAGER_H
