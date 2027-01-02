#include "sensor_manager.h"
#include "hardware_config.h"
#include "driver/i2c_master.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include <string.h>
#include "power_management.h"
#include "rtc_manager.h"
#include "config_manager.h"

static const char *TAG = "SENSOR_MGMT";

#define I2C_TIMEOUT_MS      1000
/* Sentinel written to the CSV when a sensor fails, so a failed read is
 * distinguishable from a real (or stub) value instead of silently
 * logging plausible-looking numbers. */
#define SENSOR_FAIL_VALUE   LOG_FAIL_VALUE /* shared sentinel: sensor_manager.h */

/* ---------------- SHT41 (addr 0x44) ---------------- */
#define SHT41_ADDR          0x44
#define SHT41_CMD_MEASURE   0xFD /* high-precision, no heater */
#define SHT41_CMD_RESET      0x94 /* soft reset (required after power-on) */

static i2c_master_dev_handle_t s_sht41_handle;

static uint8_t sht41_crc8(const uint8_t *data, size_t len) {
    /* Sensirion CRC-8: poly 0x31, init 0xFF (not 0x00 -- with 0x00 the
     * test vector {0xBE, 0xEF} gives 0x13 instead of the correct 0x92,
     * and every valid reading was rejected). */
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

static esp_err_t sht41_init(void) {
    i2c_device_config_t cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = SHT41_ADDR,
        .scl_speed_hz = 100000,
        .scl_wait_us = 10000, /* tolerate SCL stretching while measuring */
        .flags = { .disable_ack_check = false },
    };
    esp_err_t ret = i2c_master_bus_add_device(ds3231_get_bus_handle(), &cfg, &s_sht41_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SHT41: bus_add_device failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = i2c_master_probe(ds3231_get_bus_handle(), SHT41_ADDR, I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SHT41 not detected at 0x%02X: %s", SHT41_ADDR, esp_err_to_name(ret));
        i2c_master_bus_rm_device(s_sht41_handle);
        s_sht41_handle = NULL;
        return ret;
    }
    ESP_LOGI(TAG, "SHT41 detected at 0x%02X", SHT41_ADDR);
    /* SHT4x datasheet: a soft reset is required after power-on
     * before the first measurement. Without it the first 0xFD
     * read consistently returned garbage (all-0x27 bytes, bad
     * CRC) and only the retry succeeded. */
    uint8_t reset_cmd = SHT41_CMD_RESET;
    if (i2c_master_transmit(s_sht41_handle, &reset_cmd, 1, I2C_TIMEOUT_MS) != ESP_OK) {
        ESP_LOGW(TAG, "SHT41 soft reset failed; first read may need a retry");
    }
    vTaskDelay(pdMS_TO_TICKS(5)); /* soft reset completes within 1 ms */
    return ESP_OK;
}

static esp_err_t read_sht41(sht41_data_t *data) {
    if (s_sht41_handle == NULL) return ESP_ERR_INVALID_STATE;
    uint8_t buf[6] = {0}; /* T msb, T lsb, CRC, RH msb, RH lsb, CRC */
    /* Retry the whole command+read cycle on NACK, timeout, and CRC
     * failure alike: a marginal bus can corrupt bits as well as
     * dropping ACKs. The delay covers the 11 ms max measurement
     * time plus margin. */
    for (int attempt = 0; attempt < 3; attempt++) {
        uint8_t cmd = SHT41_CMD_MEASURE;
        esp_err_t ret = i2c_master_transmit(s_sht41_handle, &cmd, 1, I2C_TIMEOUT_MS);
        if (ret == ESP_OK) {
            vTaskDelay(pdMS_TO_TICKS(15));
            ret = i2c_master_receive(s_sht41_handle, buf, sizeof(buf), I2C_TIMEOUT_MS);
        }
        if (ret == ESP_OK && sht41_crc8(buf, 2) == buf[2] && sht41_crc8(buf + 3, 2) == buf[5]) {
            goto good_read;
        }
        /* Per-attempt detail at debug only: a first-attempt miss is
         * routine on a marginal bus and was cluttering the error log.
         * The final failure is still ESP_LOGE below. */
        ESP_LOGD(TAG, "SHT41: attempt %d failed (%s) raw=%02X %02X %02X %02X %02X %02X calcCRC=%02X/%02X",
                 attempt + 1, esp_err_to_name(ret), buf[0], buf[1], buf[2], buf[3], buf[4], buf[5],
                 sht41_crc8(buf, 2), sht41_crc8(buf + 3, 2));
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGE(TAG, "SHT41: read failed after retries");
    return ESP_FAIL;

good_read:
    uint16_t raw_t = ((uint16_t)buf[0] << 8) | buf[1];
    uint16_t raw_h = ((uint16_t)buf[3] << 8) | buf[4];
    data->temperature_c = -45.0f + 175.0f * (raw_t / 65535.0f);
    data->humidity_rh = -6.0f + 125.0f * (raw_h / 65535.0f);
    ESP_LOGI(TAG, "SHT41: %.2f C, %.2f %%RH", data->temperature_c, data->humidity_rh);
    return ESP_OK;
}

/* ---------------- BME280 (addr 0x76, some modules 0x77) ---------------- */
#define BME280_REG_CHIP_ID  0xD0
#define BME280_REG_CALIB_0  0x88 /* 0x88..0x9F: T/P calibration */
#define BME280_REG_CALIB_1  0xE1 /* 0xE1..0xE4, 0xE2..0xE7: humidity */
#define BME280_REG_CTRL_HUM 0xF2 /* osrs_h[2:0]; 0 = skipped (adc_H=0x8000) */
#define BME280_REG_CONFIG   0xF5
#define BME280_REG_CTRL     0xF4
#define BME280_REG_DATA     0xF7
#define BME280_CHIP_ID      0x60

static i2c_master_dev_handle_t s_bme280_handle;
static uint8_t s_bme280_addr;

/* Calibration coefficients, read once at init (datasheet, Table 22). */
static uint16_t s_dig_t1;
static int16_t  s_dig_t2, s_dig_t3;
static uint16_t s_dig_p1;
static int16_t  s_dig_p2, s_dig_p3, s_dig_p4, s_dig_p5, s_dig_p6, s_dig_p7,
                s_dig_p8, s_dig_p9;
static uint8_t  s_dig_h1;
static int16_t  s_dig_h2, s_dig_h4, s_dig_h5, s_dig_h6;
static uint8_t  s_dig_h3;

static esp_err_t bme280_write_reg(uint8_t reg, uint8_t val) {
    uint8_t buf[2] = { reg, val };
    return i2c_master_transmit(s_bme280_handle, buf, sizeof(buf), I2C_TIMEOUT_MS);
}

static esp_err_t bme280_read_regs(uint8_t reg, uint8_t *out, size_t len) {
    return i2c_master_transmit_receive(s_bme280_handle, &reg, 1, out, len, I2C_TIMEOUT_MS);
}

/* Write a config register and verify by read-back. A write can ACK
 * while its data bits are corrupted on a marginal bus, silently
 * leaving e.g. osrs_h off (adc_H stuck at 0x8000). */
static esp_err_t bme280_write_and_verify(uint8_t reg, uint8_t val) {
    for (int attempt = 0; attempt < 3; attempt++) {
        esp_err_t ret = bme280_write_reg(reg, val);
        uint8_t actual = 0xFF;
        if (ret == ESP_OK) ret = bme280_read_regs(reg, &actual, 1);
        if (ret == ESP_OK && actual == val) return ESP_OK;
        ESP_LOGW(TAG, "BME280: reg 0x%02X write %02X -> read-back %02X (%s), retrying",
                 reg, val, actual, esp_err_to_name(ret));
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return ESP_FAIL;
}

static int16_t le16s(const uint8_t *p) {
    return (int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}
static uint16_t le16u(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static esp_err_t bme280_init(void) {
    /* Probe both common addresses; most breakouts use 0x76. */
    for (uint8_t addr = 0x76; addr <= 0x77; addr++) {
        i2c_device_config_t cfg = {
            .dev_addr_length = I2C_ADDR_BIT_LEN_7,
            .device_address = addr,
            .scl_speed_hz = 100000,
            .scl_wait_us = 0,
            .flags = { .disable_ack_check = false },
        };
        esp_err_t ret = i2c_master_bus_add_device(ds3231_get_bus_handle(), &cfg, &s_bme280_handle);
        if (ret != ESP_OK) continue;
        uint8_t id = 0;
        if (bme280_read_regs(BME280_REG_CHIP_ID, &id, 1) != ESP_OK || id != BME280_CHIP_ID) {
            i2c_master_bus_rm_device(s_bme280_handle);
            s_bme280_handle = NULL;
            continue;
        }
        s_bme280_addr = addr;
        ESP_LOGI(TAG, "BME280 detected at 0x%02X (chip ID 0x%02X)", addr, id);
        break;
    }
    if (s_bme280_handle == NULL) {
        ESP_LOGE(TAG, "BME280 not detected at 0x76 or 0x77");
        return ESP_FAIL;
    }

    /* 26 bytes: 0x88..0xA1. The last byte (0xA1) is dig_H1, which
     * lives at the end of the T/P block, not in the 0xE1 block. */
    uint8_t c[26];
    esp_err_t ret = bme280_read_regs(BME280_REG_CALIB_0, c, sizeof(c));
    if (ret != ESP_OK) return ret;
    s_dig_t1 = le16u(c + 0);  s_dig_t2 = le16s(c + 2);  s_dig_t3 = le16s(c + 4);
    s_dig_p1 = le16u(c + 6);  s_dig_p2 = le16s(c + 8);  s_dig_p3 = le16s(c + 10);
    s_dig_p4 = le16s(c + 12); s_dig_p5 = le16s(c + 14); s_dig_p6 = le16s(c + 16);
    s_dig_p7 = le16s(c + 18); s_dig_p8 = le16s(c + 20); s_dig_p9 = le16s(c + 22);
    s_dig_h1 = c[25];

    /* Humidity calibration, 0xE1..0xE7, parsed exactly as in Bosch
     * SensorAPI parse_humidity_calib_data():
     *   E1 = H2 LSB, E2 = H2 MSB, E3 = H3,
     *   E4 = H4 MSB (signed byte), E5 = H4 LSB (low nibble) | H5 LSB (high),
     *   E6 = H5 MSB (signed byte), E7 = H6 (signed byte). */
    uint8_t h[7];
    ret = bme280_read_regs(BME280_REG_CALIB_1, h, sizeof(h));
    if (ret != ESP_OK) return ret;
    s_dig_h2 = le16s(h + 0); /* h[1] (E2) << 8 | h[0] (E1) */
    s_dig_h3 = h[2];
    /* *16, not <<4, on a signed byte (left-shifting a negative
     * value is UB in C; multiplication is exact and sign-preserving). */
    s_dig_h4 = ((int16_t)(int8_t)h[3] * 16) | (h[4] & 0x0F);
    s_dig_h5 = ((int16_t)(int8_t)h[5] * 16) | (h[4] >> 4);
    s_dig_h6 = (int8_t)h[6];
    ESP_LOGI(TAG, "BME280: dig_H1=%u dig_H2=%d dig_H3=%u dig_H4=%d dig_H5=%d dig_H6=%d",
             s_dig_h1, s_dig_h2, s_dig_h3, s_dig_h4, s_dig_h5, s_dig_h6);

    /* osrs_h x1 in ctrl_hum (0xF2) -- NOT in CONFIG; writing 0x20 to
     * CONFIG only sets standby time and left osrs_h at 0, so adc_H
     * stayed 0x8000. ctrl_hum changes apply only after a ctrl_meas
     * write, so it must be written before CTRL. CONFIG 0x00: no
     * filter. Then osrs_t x1, osrs_p x1, normal mode. */
    if (bme280_write_and_verify(BME280_REG_CTRL_HUM, 0x01) != ESP_OK ||
        bme280_write_and_verify(BME280_REG_CONFIG, 0x00) != ESP_OK ||
        bme280_write_and_verify(BME280_REG_CTRL, 0x27) != ESP_OK) {
        ESP_LOGE(TAG, "BME280: ctrl_hum/config/ctrl write verification failed");
        return ESP_FAIL;
    }
    (void)s_bme280_addr;
    return ESP_OK;
}

static int32_t bme280_compensate_temperature(int32_t adc_t) {
    int32_t var1 = (((adc_t >> 3) - ((int32_t)s_dig_t1 << 1)) * (int32_t)s_dig_t2) >> 11;
    int32_t var2 = ((((adc_t >> 4) - (int32_t)s_dig_t1) * ((adc_t >> 4) - (int32_t)s_dig_t1)) >> 12)
                   * (int32_t)s_dig_t3 >> 14;
    return var1 + var2; /* t_fine, needed by pressure compensation */
}

static esp_err_t read_bme280(bme280_data_t *data) {
    if (s_bme280_handle == NULL) return ESP_ERR_INVALID_STATE;
    /* Sanity-check osrs_h at read time and re-apply ctrl_hum if needed. */
    uint8_t ctrl_hum = 0xFF;
    if (bme280_read_regs(BME280_REG_CTRL_HUM, &ctrl_hum, 1) == ESP_OK) {
        ESP_LOGI(TAG, "BME280: ctrl_hum=0x%02X", ctrl_hum);
        if ((ctrl_hum & 0x07) == 0) {
            ESP_LOGW(TAG, "BME280: osrs_h not applied; rewriting ctrl_hum");
            bme280_write_and_verify(BME280_REG_CTRL_HUM, 0x01);
        }
    }
    uint8_t buf[8] = {0};
    /* Start at the stale sentinel so a failed final attempt cannot
     * slip through the freshness check on zeroed values. */
    int32_t adc_p = 0x80000, adc_t = 0x80000, adc_h = 0x8000;
    /* Burst logging wants a single forced measurement per wake, not
     * continuous normal mode: trigger, wait, read, and re-trigger on
     * stale (0x8000 = no measurement yet) P/T data. */
    for (int attempt = 0; attempt < 3; attempt++) {
        if (bme280_write_and_verify(BME280_REG_CTRL, 0x25) != ESP_OK) {
            ESP_LOGW(TAG, "BME280: forced-mode trigger failed (attempt %d)", attempt + 1);
            continue;
        }
        vTaskDelay(pdMS_TO_TICKS(30)); /* x1/x1/x1 forced measurement + margin */
        if (bme280_read_regs(BME280_REG_DATA, buf, sizeof(buf)) != ESP_OK) {
            ESP_LOGW(TAG, "BME280: data read failed (attempt %d)", attempt + 1);
            continue;
        }
        if (attempt == 0) {
            ESP_LOGI(TAG, "BME280: raw=%02X %02X %02X %02X %02X %02X %02X %02X",
                     buf[0], buf[1], buf[2], buf[3], buf[4], buf[5], buf[6], buf[7]);
        }
        adc_p = ((int32_t)buf[0] << 12) | ((int32_t)buf[1] << 4) | (buf[2] >> 4);
        adc_t = ((int32_t)buf[3] << 12) | ((int32_t)buf[4] << 4) | (buf[5] >> 4);
        adc_h = ((int32_t)buf[6] << 8) | buf[7];
        if (adc_p != 0x80000 && adc_t != 0x80000) break;
        ESP_LOGW(TAG, "BME280: stale P/T data (adc_P=%lx adc_T=%lx adc_H=%lx), re-triggering",
                 (unsigned long)adc_p, (unsigned long)adc_t, (unsigned long)adc_h);
    }
    if (adc_p == 0x80000 || adc_t == 0x80000) {
        ESP_LOGE(TAG, "BME280: no fresh P/T data after retries (adc_P=%lx adc_T=%lx adc_H=%lx)",
                 (unsigned long)adc_p, (unsigned long)adc_t, (unsigned long)adc_h);
        return ESP_FAIL;
    }
    if (adc_h == 0x8000) {
        /* Humidity channel dead (config verified above) but P/T are
         * fresh: keep them, mark only humidity as failed. */
        ESP_LOGW(TAG, "BME280: adc_H still 0x8000 with osrs_h enabled; marking humidity %f",
                 (double)SENSOR_FAIL_VALUE);
        data->humidity_rh = SENSOR_FAIL_VALUE;
    }

    int32_t t_fine = bme280_compensate_temperature(adc_t);
    int32_t temp_c_x100 = (t_fine * 5 + 128) >> 8;
    data->temperature_c = temp_c_x100 / 100.0f; /* keep even if pressure fails below */
    data->pressure_pa = SENSOR_FAIL_VALUE;    /* overwritten on pressure success */

    /* Pressure compensation, Bosch datasheet int32 version. Returns Pa. */
    int32_t var1 = (t_fine >> 1) - 64000;
    int32_t var2 = (((var1 >> 2) * (var1 >> 2)) >> 11) * (int32_t)s_dig_p6;
    var2 = var2 + ((var1 * (int32_t)s_dig_p5) << 1);
    var2 = (var2 >> 2) + (((int32_t)s_dig_p4) << 16);
    var1 = ((((int32_t)s_dig_p3 * (((var1 >> 2) * (var1 >> 2)) >> 13)) >> 3)
            + (((int32_t)s_dig_p2 * var1) >> 1)) >> 18;
    var1 = (((32768 + var1) * (int32_t)s_dig_p1) >> 15);
    if (var1 == 0) {
        ESP_LOGE(TAG, "BME280: pressure compensation divisor is zero; marking pressure %f",
                 (double)SENSOR_FAIL_VALUE);
    } else {
        uint32_t p = (uint32_t)((int32_t)1048576 - adc_p - (var2 >> 12)) * 3125;
        if (p < 0x80000000u) {
            p = (p << 1) / (uint32_t)var1;
        } else {
            p = (p / (uint32_t)var1) * 2;
        }
        var1 = (((int32_t)s_dig_p9 * (int32_t)(((p >> 3) * (p >> 3)) >> 13)) >> 12);
        var2 = (((int32_t)(p >> 2) * (int32_t)s_dig_p8) >> 13);
        p = (uint32_t)((int32_t)p + ((var1 + var2 + (int32_t)s_dig_p7) >> 4));
        if (p < 30000 || p > 110000) {
            ESP_LOGE(TAG, "BME280: implausible pressure %lu Pa (adc_P=%ld, t_fine=%ld, dig_P1=%u); marking pressure %f",
                     (unsigned long)p, (long)adc_p, (long)t_fine, (unsigned)s_dig_p1,
                     (double)SENSOR_FAIL_VALUE);
        } else {
            data->pressure_pa = (float)p; /* canonical Pa; unit conversion at CSV write */
        }
    }

    if (adc_h == 0x8000) goto humidity_done; /* sentinel already set above */
    /* Humidity compensation: Bosch SensorAPI int32 sequence,
     * verified against boschsensortec/BME280_SensorAPI
     * compensate_humidity(). Computed in int64_t: the int32
     * version overflows (UB) for legal 12-bit dig_H4/dig_H5
     * extremes (e.g. dig_H4 = -2048 with adc_H near full scale
     * makes adc_H*16384 - dig_H4*1048576 exceed INT32_MAX).
     * Integer division truncates toward zero in both widths, so
     * results are identical for every in-range input. */
    int64_t var_h1 = (int64_t)t_fine - 76800;
    int64_t var_h2 = (int64_t)adc_h * 16384;
    int64_t var_h3 = (int64_t)s_dig_h4 * 1048576;
    int64_t var_h4 = (int64_t)s_dig_h5 * var_h1;
    int64_t var_h5 = (((var_h2 - var_h3) - var_h4) + 16384) / 32768;
    var_h2 = (var_h1 * (int64_t)s_dig_h6) / 1024;
    var_h3 = (var_h1 * (int64_t)s_dig_h3) / 2048;
    var_h4 = ((var_h2 * (var_h3 + 32768)) / 1024) + 2097152;
    var_h2 = ((var_h4 * (int64_t)s_dig_h2) + 8192) / 16384;
    var_h3 = var_h5 * var_h2;
    var_h4 = ((var_h3 / 32768) * (var_h3 / 32768)) / 128;
    var_h5 = var_h3 - ((var_h4 * (int64_t)s_dig_h1) / 16);
    if (var_h5 < 0) var_h5 = 0;
    if (var_h5 > 419430400) var_h5 = 419430400;
    data->humidity_rh = (float)(var_h5 / 4096) / 1024.0f;
    if (data->humidity_rh > 100.0f) data->humidity_rh = 100.0f;

humidity_done:
    ESP_LOGI(TAG, "BME280: %.2f C, %.2f %%RH, %.0f Pa",
             data->temperature_c, data->humidity_rh, data->pressure_pa);
    return ESP_OK;
}

/* ---------------- Lifecycle ---------------- */

/* Bus ownership: rtc_manager creates the bus (ds3231_init must run
 * first); sensor_mgmt_init only adds this module's devices to it. */
esp_err_t sensor_mgmt_init(void) {
    if (ds3231_get_bus_handle() == NULL) {
        ESP_LOGE(TAG, "I2C bus not ready -- call ds3231_init() first");
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t ret = ESP_OK;
    if (sht41_init() != ESP_OK) ret = ESP_FAIL;
    if (bme280_init() != ESP_OK) ret = ESP_FAIL;
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "One or more sensors failed to initialize; reads will report %f sentinel",
                 (double)SENSOR_FAIL_VALUE);
    }
    return ret;
}

esp_err_t sensor_mgmt_deinit(void) {
    if (s_sht41_handle != NULL) {
        i2c_master_bus_rm_device(s_sht41_handle);
        s_sht41_handle = NULL;
    }
    if (s_bme280_handle != NULL) {
        i2c_master_bus_rm_device(s_bme280_handle);
        s_bme280_handle = NULL;
    }
    return ESP_OK;
}

/* Inverse-variance weighted mean of two readings, using each
 * sensor's datasheet typical accuracy as its 1-sigma uncertainty.
 * A failed (sentinel) reading is dropped; with only one valid
 * reading the fused value is that reading, and with none it is
 * the sentinel. */
static float fuse_value(float a, float sigma_a, float b, float sigma_b) {
    bool a_ok = a > LOG_FAIL_VALUE;
    bool b_ok = b > LOG_FAIL_VALUE;
    if (a_ok && b_ok) {
        float wa = 1.0f / (sigma_a * sigma_a);
        float wb = 1.0f / (sigma_b * sigma_b);
        return (a * wa + b * wb) / (wa + wb);
    }
    if (a_ok) return a;
    if (b_ok) return b;
    return LOG_FAIL_VALUE;
}

static float delta_value(float sht41, float bme280) {
    if (sht41 > LOG_FAIL_VALUE && bme280 > LOG_FAIL_VALUE) {
        return sht41 - bme280;
    }
    return LOG_FAIL_VALUE;
}

/* Calibration handling (config): calibrate_temperature is the
 * temperature twin of calibrate_humidity -- same one-shot,
 * co-located, at-least-3-samples, inverse-variance-reference
 * contract, with the temperature sigmas and the
 * *_temperature_offset_c keys. On a temperature-calibration
 * wake each sensor's temperature is the burst mean instead
 * of the first reading, so one noisy sample cannot skew
 * the learned offset. */
/* Humidity handling (config):
 * - Averaging (humidity_averaging_enabled): each sensor's
 *   humidity is the mean of humidity_average_samples readings
 *   taken independently; temperature/pressure still come from
 *   a single reading. Failed readings never enter the mean.
 * - Manual offsets are added afterwards, before fusion/deltas.
 * - calibrate_humidity (one-shot): set it to true only when
 *   both sensors are right next to each other. The next wake
 *   samples each sensor independently (at least 3 times, or
 *   humidity_average_samples if larger), uses the inverse-
 *   variance fused humidity -- weighted by each sensor's
 *   datasheet error (SHT41_HUMIDITY_SIGMA_RH /
 *   BME280_HUMIDITY_SIGMA_RH) -- as the reference, and folds
 *   each sensor's error against that reference into its
 *   saved manual offset. The flag is then cleared in
 *   config.json, so later wakes (sensors apart) just use
 *   the learned offsets and never recalibrate. Skipped, flag
 *   left on, unless both sensors give valid humidity. */
static uint32_t burst_sample_count(void) {
    /* The burst length is driven by humidity averaging, but a
     * one-shot calibration (either kind) also needs a burst of
     * at least 3 so the learned offset is not taken from a
     * single noisy reading. */
    uint32_t samples = config_humidity_averaging_enabled() ? config_humidity_average_samples() : 1;
    if ((config_calibrate_humidity() || config_calibrate_temperature()) && samples < 3) samples = 3;
    return samples;
}

static float clamp_humidity(float value) {
    return value < 0.0f ? 0.0f : value > 100.0f ? 100.0f : value;
}

static float apply_humidity_offset(float value, float offset) {
    if (value <= LOG_FAIL_VALUE) return value;
    return clamp_humidity(value + offset);
}

/* One-shot calibration: fold each sensor's error against
 * the inverse-variance fused reference into its saved
 * manual offset, then apply the same correction to this
 * wake's readings. Only called when both readings are
 * valid. If saving fails the correction is not applied
 * (config_record_humidity_calibration restored the old
 * offsets and left the flag on) and a later wake retries. */
static void calibrate_humidity_readings(float *sht41_h, float *bme280_h) {
    float ws = 1.0f / (SHT41_HUMIDITY_SIGMA_RH * SHT41_HUMIDITY_SIGMA_RH);
    float wb = 1.0f / (BME280_HUMIDITY_SIGMA_RH * BME280_HUMIDITY_SIGMA_RH);
    float reference = (ws * *sht41_h + wb * *bme280_h) / (ws + wb);
    float sht41_delta = reference - *sht41_h;
    float bme280_delta = reference - *bme280_h;
    if (config_record_humidity_calibration(sht41_delta, bme280_delta) != ESP_OK) {
        ESP_LOGE(TAG, "Humidity calibration: could not save learned offsets; keeping readings uncalibrated and retrying next wake");
        return;
    }
    *sht41_h = clamp_humidity(*sht41_h + sht41_delta);
    *bme280_h = clamp_humidity(*bme280_h + bme280_delta);
    ESP_LOGI(TAG, "Humidity calibration: reference %.2f %%RH, SHT41 offset %+.2f, BME280 offset %+.2f (saved; calibrate_humidity cleared)",
             reference, sht41_delta, bme280_delta);
}

static float clamp_temperature(float value) {
    return value < -50.0f ? -50.0f : value > 130.0f ? 130.0f : value;
}

static float apply_temperature_offset(float value, float offset) {
    if (value <= LOG_FAIL_VALUE) return value;
    return clamp_temperature(value + offset);
}

/* One-shot temperature calibration: the humidity version with
 * temperature sigmas and offsets. Same contract -- only called
 * when both readings are valid; if saving fails the correction
 * is not applied and a later wake retries. */
static void calibrate_temperature_readings(float *sht41_t, float *bme280_t) {
    float ws = 1.0f / (SHT41_TEMP_SIGMA_C * SHT41_TEMP_SIGMA_C);
    float wb = 1.0f / (BME280_TEMP_SIGMA_C * BME280_TEMP_SIGMA_C);
    float reference = (ws * *sht41_t + wb * *bme280_t) / (ws + wb);
    float sht41_delta = reference - *sht41_t;
    float bme280_delta = reference - *bme280_t;
    if (config_record_temperature_calibration(sht41_delta, bme280_delta) != ESP_OK) {
        ESP_LOGE(TAG, "Temperature calibration: could not save learned offsets; keeping readings uncalibrated and retrying next wake");
        return;
    }
    *sht41_t = clamp_temperature(*sht41_t + sht41_delta);
    *bme280_t = clamp_temperature(*bme280_t + bme280_delta);
    ESP_LOGI(TAG, "Temperature calibration: reference %.2f C, SHT41 offset %+.2f, BME280 offset %+.2f (saved; calibrate_temperature cleared)",
             reference, sht41_delta, bme280_delta);
}

esp_err_t sensor_mgmt_read_all(sensor_data_t *data, log_entry_t *entry) {
    /* Each sensor is independent: a failure marks only that sensor's
     * fields with the sentinel and the cycle still logs the rest. */
    data->sht41.temperature_c = SENSOR_FAIL_VALUE;
    data->sht41.humidity_rh = SENSOR_FAIL_VALUE;
    data->bme280.temperature_c = SENSOR_FAIL_VALUE;
    data->bme280.humidity_rh = SENSOR_FAIL_VALUE;
    data->bme280.pressure_pa = SENSOR_FAIL_VALUE;

    uint32_t samples = burst_sample_count();
    bool calibrate_temp = config_calibrate_temperature();
    bool sht_ok = false, bme_ok = false;
    float hum_sum = 0.0f;
    uint32_t hum_n = 0;
    float temp_sum = 0.0f;
    uint32_t temp_n = 0;
    for (uint32_t i = 0; i < samples; i++) {
        sht41_data_t sample;
        if (read_sht41(&sample) != ESP_OK) continue;
        if (!sht_ok) data->sht41.temperature_c = sample.temperature_c;
        sht_ok = true;
        temp_sum += sample.temperature_c;
        temp_n++;
        hum_sum += sample.humidity_rh;
        hum_n++;
    }
    if (sht_ok && calibrate_temp && temp_n > 0) {
        /* Calibration wake: use the burst mean, not the first
         * reading, so one noisy sample cannot skew the offset. */
        data->sht41.temperature_c = temp_sum / (float)temp_n;
        if (samples > 1) ESP_LOGI(TAG, "SHT41 temperature: averaged %u readings -> %.2f C", temp_n, data->sht41.temperature_c);
    }
    if (sht_ok) {
        data->sht41.humidity_rh = hum_sum / (float)hum_n;
        if (samples > 1) {
            ESP_LOGI(TAG, "SHT41 humidity: averaged %u readings -> %.2f %%RH", hum_n, data->sht41.humidity_rh);
        }
    } else {
        ESP_LOGE(TAG, "SHT41 read failed; marking its T/RH as %f", (double)SENSOR_FAIL_VALUE);
    }
    hum_sum = 0.0f;
    hum_n = 0;
    temp_sum = 0.0f;
    temp_n = 0;
    for (uint32_t i = 0; i < samples; i++) {
        bme280_data_t sample;
        if (read_bme280(&sample) != ESP_OK) continue;
        if (!bme_ok) data->bme280.temperature_c = sample.temperature_c; /* first good reading */
        temp_sum += sample.temperature_c;
        temp_n++;
        if (data->bme280.pressure_pa <= LOG_FAIL_VALUE && sample.pressure_pa > LOG_FAIL_VALUE) {
            data->bme280.pressure_pa = sample.pressure_pa;
        }
        bme_ok = true;
        if (sample.humidity_rh > LOG_FAIL_VALUE) {
            hum_sum += sample.humidity_rh;
            hum_n++;
        }
    }
    if (bme_ok && calibrate_temp && temp_n > 0) {
        data->bme280.temperature_c = temp_sum / (float)temp_n;
        if (samples > 1) ESP_LOGI(TAG, "BME280 temperature: averaged %u readings -> %.2f C", temp_n, data->bme280.temperature_c);
    }
    if (bme_ok) {
        if (hum_n > 0) data->bme280.humidity_rh = hum_sum / (float)hum_n;
        if (samples > 1 && hum_n > 0) {
            ESP_LOGI(TAG, "BME280 humidity: averaged %u readings -> %.2f %%RH", hum_n, data->bme280.humidity_rh);
        }
    } else {
        ESP_LOGE(TAG, "BME280 read failed; marking its T/RH/P as %f", (double)SENSOR_FAIL_VALUE);
    }
    data->sht41.temperature_c = apply_temperature_offset(data->sht41.temperature_c, config_sht41_temperature_offset_c());
    data->bme280.temperature_c = apply_temperature_offset(data->bme280.temperature_c, config_bme280_temperature_offset_c());
    data->sht41.humidity_rh = apply_humidity_offset(data->sht41.humidity_rh, config_sht41_humidity_offset_rh());
    data->bme280.humidity_rh = apply_humidity_offset(data->bme280.humidity_rh, config_bme280_humidity_offset_rh());
    if (config_calibrate_humidity() && data->sht41.humidity_rh > LOG_FAIL_VALUE &&
        data->bme280.humidity_rh > LOG_FAIL_VALUE) {
        calibrate_humidity_readings(&data->sht41.humidity_rh, &data->bme280.humidity_rh);
    } else if (config_calibrate_humidity()) {
        ESP_LOGW(TAG, "Humidity calibration skipped: both sensors must give valid humidity");
    }
    if (config_calibrate_temperature() && data->sht41.temperature_c > LOG_FAIL_VALUE &&
        data->bme280.temperature_c > LOG_FAIL_VALUE) {
        calibrate_temperature_readings(&data->sht41.temperature_c, &data->bme280.temperature_c);
    } else if (config_calibrate_temperature()) {
        ESP_LOGW(TAG, "Temperature calibration skipped: both sensors must give valid temperature");
    }

    entry->sht41_temperature_c = data->sht41.temperature_c;
    entry->sht41_humidity_rh = data->sht41.humidity_rh;
    entry->bme280_temperature_c = data->bme280.temperature_c;
    entry->bme280_humidity_rh = data->bme280.humidity_rh;
    entry->bme280_pressure_pa = data->bme280.pressure_pa;
    /* Fused and delta columns are always computed; the CSV writer
     * decides which ones to emit (sensor_columns / include_deltas).
     * Fusion assumes both sensors see the same air -- if they are
     * stationed apart, the fused value is a weighted average of
     * two places, not the truth at either one. */
    entry->temperature_c = fuse_value(data->sht41.temperature_c, SHT41_TEMP_SIGMA_C,
                                      data->bme280.temperature_c, BME280_TEMP_SIGMA_C);
    entry->humidity_rh = fuse_value(data->sht41.humidity_rh, SHT41_HUMIDITY_SIGMA_RH,
                                    data->bme280.humidity_rh, BME280_HUMIDITY_SIGMA_RH);
    entry->temperature_delta_c = delta_value(data->sht41.temperature_c, data->bme280.temperature_c);
    entry->humidity_delta_rh = delta_value(data->sht41.humidity_rh, data->bme280.humidity_rh);
    ESP_LOGD(TAG, "Fused: %.2f C, %.2f %%RH (dT %+.2f C, dRH %+.2f %%RH)",
             entry->temperature_c, entry->humidity_rh,
             entry->temperature_delta_c, entry->humidity_delta_rh);
    entry->battery_voltage = read_battery_voltage();
    entry->timestamp_fallback = false;

    /* DS3231 holds UTC. Derive local time from the epoch with
     * localtime_r(), which applies the config timezone (incl. DST)
     * installed by config_apply_timezone(). */
    struct tm utc_tm;
    esp_err_t ret = ds3231_get_time(&utc_tm);
    if (ret == ESP_OK) {
        time_t epoch = utc_tm_to_epoch(&utc_tm);
        struct tm utc_out, local_out;
        if (gmtime_r(&epoch, &utc_out) != NULL && localtime_r(&epoch, &local_out) != NULL) {
            format_timestamp(&utc_out, entry->timestamp_utc, sizeof(entry->timestamp_utc));
            format_timestamp(&local_out, entry->timestamp_local, sizeof(entry->timestamp_local));
        } else {
            entry->timestamp_fallback = true;
            ESP_LOGW(TAG, "Time conversion failed, using fallback timestamps");
            snprintf(entry->timestamp_utc, sizeof(entry->timestamp_utc), "1970-01-01 00:00:00");
            snprintf(entry->timestamp_local, sizeof(entry->timestamp_local), "1970-01-01 00:00:00");
        }
    } else {
        entry->timestamp_fallback = true;
        ESP_LOGW(TAG, "Failed to read RTC time (%s), using fallback timestamps",
                 esp_err_to_name(ret));
        snprintf(entry->timestamp_utc, sizeof(entry->timestamp_utc), "1970-01-01 00:00:00");
        snprintf(entry->timestamp_local, sizeof(entry->timestamp_local), "1970-01-01 00:00:00");
    }
    /* Entry is fully populated (sentinels where a sensor failed),
     * so main.c still writes the row; only signal total sensor
     * failure so the caller can warn. */
    return (sht_ok || bme_ok) ? ESP_OK : ESP_FAIL;
}
