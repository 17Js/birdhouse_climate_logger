#include "rtc_manager.h"
#include "hardware_config.h"
#include "driver/i2c_master.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <errno.h>

static const char *TAG = "RTC_MGMT";

#define DS3231_ADDR         0x68
#define REG_SECONDS         0x00
#define REG_MINUTES         0x01
#define REG_HOURS           0x02
#define REG_DAY_OF_WEEK     0x03
#define REG_DATE            0x04
#define REG_MONTH           0x05
#define REG_YEAR            0x06
#define I2C_TIMEOUT_MS      1000

static i2c_master_bus_handle_t s_bus_handle;
static i2c_master_dev_handle_t s_dev_handle;

static uint8_t bcd_to_decimal(uint8_t val) {
    return ((val >> 4) * 10) + (val & 0x0F);
}

static uint8_t decimal_to_bcd(uint8_t val) {
    return ((val / 10) << 4) | (val % 10);
}

esp_err_t ds3231_init(void) {
    /* rtc_manager owns the shared I2C bus (SDA=GPIO 1, SCL=GPIO 3);
     * sensor drivers add their devices to this bus via
     * i2c_master_bus_add_device() instead of creating their own. */
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = GPIO_I2C_SDA_PIN,
        .scl_io_num = GPIO_I2C_SCL_PIN,
        .clk_source = I2C_CLK_SRC_DEFAULT, /* required: unset => unknown clk src */
        .glitch_ignore_cnt = 7,
        .intr_priority = 0,
        .trans_queue_depth = 0,
        /* No internal pull-ups: the SDA/SCL lines run to the switched
         * load rail, so pull-ups would back-feed the unpowered peripherals.
         * External pull-ups to the switched rail are required instead.
         * WARNING: the DS3231 module also has ~14k pull-DOWNS to GND.
         * With only 10k pull-ups the bus high level is 3.3*14/(10+14)
         * = 1.92 V, below the ESP32-C3 VIH (~2.48 V), so ACKs are lost.
         * Either lift the DS3231 pull-downs or use 2.2k pull-ups to the
         * switched rail (high = 2.85 V). Series resistors on SDA/SCL
         * do not fix this -- they only slow the rise further. */
        .flags = { .enable_internal_pullup = false },
    };
    esp_err_t ret = i2c_new_master_bus(&bus_cfg, &s_bus_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_new_master_bus failed: %s", esp_err_to_name(ret));
        return ret;
    }

    i2c_device_config_t dev_cfg = {
        .dev_addr_length = I2C_ADDR_BIT_LEN_7,
        .device_address = DS3231_ADDR,
        .scl_speed_hz = 100000,
        .scl_wait_us = 0,
        .flags = { .disable_ack_check = false },
    };
    ret = i2c_master_bus_add_device(s_bus_handle, &dev_cfg, &s_dev_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "i2c_master_bus_add_device failed: %s", esp_err_to_name(ret));
        return ret;
    }

    ret = i2c_master_probe(s_bus_handle, DS3231_ADDR, I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "DS3231 not detected at address 0x%02X: %s", DS3231_ADDR, esp_err_to_name(ret));
        return ret;
    }
    ESP_LOGI(TAG, "DS3231 detected on I2C bus.");
    return ESP_OK;
}

i2c_master_bus_handle_t ds3231_get_bus_handle(void) {
    return s_bus_handle;
}

esp_err_t ds3231_deinit(void) {
    if (s_dev_handle != NULL) {
        esp_err_t ret = i2c_master_bus_rm_device(s_dev_handle);
        s_dev_handle = NULL;
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "i2c_master_bus_rm_device failed: %s", esp_err_to_name(ret));
            return ret;
        }
    }
    if (s_bus_handle != NULL) {
        esp_err_t ret = i2c_del_master_bus(s_bus_handle);
        s_bus_handle = NULL;
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "i2c_del_master_bus failed: %s", esp_err_to_name(ret));
            return ret;
        }
    }
    /* Don't leave the lines to the bus driver: explicitly drop SDA/SCL
     * to high-Z inputs with no internal pull-ups, so nothing can feed
     * the switched rail in the window before power_rail_off(). */
    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << GPIO_I2C_SDA_PIN) | (1ULL << GPIO_I2C_SCL_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&io_conf);
    gpio_pullup_dis(GPIO_I2C_SDA_PIN);
    gpio_pullup_dis(GPIO_I2C_SCL_PIN);
    gpio_pulldown_dis(GPIO_I2C_SDA_PIN);
    gpio_pulldown_dis(GPIO_I2C_SCL_PIN);
    return ESP_OK;
}

esp_err_t ds3231_get_time(struct tm *tm) {
    if (s_dev_handle == NULL) {
        ESP_LOGE(TAG, "RTC not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t reg = REG_SECONDS;
    uint8_t data[7];
    esp_err_t ret = i2c_master_transmit_receive(s_dev_handle, &reg, 1, data, 7, I2C_TIMEOUT_MS);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to read DS3231: %s", esp_err_to_name(ret));
        return ret;
    }

    tm->tm_sec  = bcd_to_decimal(data[0] & 0x7F);
    tm->tm_min  = bcd_to_decimal(data[1]);
    /* Hour register bit 6 selects 12-hour mode (bit 5 = PM).
     * Most modules are left in 24-hour mode, but masking with
     * 0x3F would keep the PM bit and decode PM hours as 32+;
     * convert properly when 12-hour mode is set instead. */
    if (data[2] & 0x40) {
        int h12 = bcd_to_decimal(data[2] & 0x1F);
        tm->tm_hour = (data[2] & 0x20) ? (h12 == 12 ? 12 : h12 + 12)
                                        : (h12 == 12 ? 0 : h12);
    } else {
        tm->tm_hour = bcd_to_decimal(data[2] & 0x3F);
    }
    tm->tm_mday = bcd_to_decimal(data[4]);
    /* Bit 7 of the month register is the century flag, not part of
     * the BCD month: masking it is required or a century-flagged
     * module decodes to tm_mon = 80 and every timestamp is garbage. */
    tm->tm_mon  = bcd_to_decimal(data[5] & 0x7F) - 1; /* tm_mon is 0-11 */
    tm->tm_year = bcd_to_decimal(data[6]) + 100; /* years since 1900 */
    /* Reject implausible register values instead of letting them
     * flow into epoch conversion / localtime_r. */
    if (tm->tm_sec > 59 || tm->tm_min > 59 || tm->tm_hour > 23 ||
        tm->tm_mday < 1 || tm->tm_mday > 31 || tm->tm_mon < 0 || tm->tm_mon > 11 ||
        tm->tm_year < 100 || tm->tm_year > 199) {
        ESP_LOGE(TAG, "DS3231 returned implausible time %04d-%02d-%02d %02d:%02d:%02d",
                 tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                 tm->tm_hour, tm->tm_min, tm->tm_sec);
        return ESP_FAIL;
    }
    tm->tm_wday = 0;
    tm->tm_yday = 0;
    tm->tm_isdst = 0;
    return ESP_OK;
}

time_t utc_tm_to_epoch(const struct tm *utc_tm) {
    /* Days from civil (1970-01-01 epoch), Howard Hinnant's algorithm. */
    int y = utc_tm->tm_year + 1900 - (utc_tm->tm_mon <= 1);
    unsigned m = (unsigned)(utc_tm->tm_mon + 1);
    unsigned d = (unsigned)utc_tm->tm_mday;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400); /* [0, 399] */
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    int64_t days = (int64_t)era * 146097 + (int64_t)doe - 719468;
    return (time_t)(days * 86400 + utc_tm->tm_hour * 3600 + utc_tm->tm_min * 60 + utc_tm->tm_sec);
}

void format_timestamp(const struct tm *tm, char *out, size_t out_size) {
    snprintf(out, out_size, "%04d-%02d-%02d %02d:%02d:%02d",
             tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
             tm->tm_hour, tm->tm_min, tm->tm_sec);
}

esp_err_t ds3231_set_time(const struct tm *tm) {
    if (s_dev_handle == NULL) {
        ESP_LOGE(TAG, "RTC not initialized");
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t data[8] = {
        REG_SECONDS,
        decimal_to_bcd(tm->tm_sec),
        decimal_to_bcd(tm->tm_min),
        decimal_to_bcd(tm->tm_hour & 0x1F),
        0x01, /* day of week (dummy) */
        decimal_to_bcd(tm->tm_mday),
        decimal_to_bcd(tm->tm_mon + 1),
        decimal_to_bcd(tm->tm_year % 100),
    };
    return i2c_master_transmit(s_dev_handle, data, sizeof(data), I2C_TIMEOUT_MS);
}

esp_err_t set_rtc_from_build_time(void) {
    static const char *months[] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec",
    };
    struct tm tm = {0};
    char mon[4] = {0};
    int mday = 0, year = 0;
    if (sscanf(__DATE__, "%3s %d %d", mon, &mday, &year) != 3 ||
        sscanf(__TIME__, "%d:%d:%d", &tm.tm_hour, &tm.tm_min, &tm.tm_sec) != 3) {
        ESP_LOGE(TAG, "Could not parse __DATE__/__TIME__ (\"%s %s\")", __DATE__, __TIME__);
        return ESP_FAIL;
    }
    for (int i = 0; i < 12; i++) {
        if (strcmp(mon, months[i]) == 0) tm.tm_mon = i;
    }
    tm.tm_mday = mday;
    tm.tm_year = year - 1900;
    tm.tm_wday = 0;
    esp_err_t ret = ds3231_set_time(&tm);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "RTC set to build time %s %s", __DATE__, __TIME__);
    }
    return ret;
}

esp_err_t ds3231_sync_system_time(void) {
    struct tm tm = {0};
    esp_err_t ret = ds3231_get_time(&tm);
    if (ret != ESP_OK) return ret;
    struct timeval tv = { .tv_sec = utc_tm_to_epoch(&tm), .tv_usec = 0 };
    if (settimeofday(&tv, NULL) != 0) {
        ESP_LOGE(TAG, "settimeofday failed (errno %d)", errno);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "System time synced from RTC: %04d-%02d-%02d %02d:%02d:%02d UTC",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    return ESP_OK;
}
