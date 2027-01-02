#include "power_management.h"
#include "config_manager.h" /* config_status_led_indicators() */
#include "sensor_manager.h" /* LOG_FAIL_VALUE */
#include "hardware_config.h"
#include "driver/gpio.h"
#include "esp_adc/adc_oneshot.h"
#if ADC_CALI_LINE_FITTING_SUPPORTED
#include "esp_adc/adc_cali_scheme.h"
#include "esp_adc/adc_cali.h"
#endif
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

static const char *TAG = "POWER_MGMT";

/* GPIO 0 is ADC1 channel 0 on ESP32-C3. ESP32-C3 only supports
 * ADC_ATTEN_DB_12 for the wide range (~0-3.1 V). */
static adc_oneshot_unit_handle_t s_adc_handle;
#if ADC_CALI_LINE_FITTING_SUPPORTED
static adc_cali_handle_t s_cali_handle;
#endif

esp_err_t power_mgmt_init(void) {
    esp_err_t ret;

    gpio_config_t io_conf = {
        .pin_bit_mask = (1ULL << GPIO_LOAD_RAIL_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&io_conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure GPIO %d: %s", GPIO_LOAD_RAIL_PIN, esp_err_to_name(ret));
        return ret;
    }
    gpio_set_level(GPIO_LOAD_RAIL_PIN, 0); /* Default: load rail OFF */

    /* SD-write disable input: active HIGH, internal pull-down.
     * Open/unwired = 0 (logging enabled, ~0 current); jumpered to
     * 3.3 V = 1 (all SD writes suppressed). Configured before the
     * safe-state call below, which no longer touches these pins. */
    gpio_config_t disable_conf = {
        .pin_bit_mask = (1ULL << GPIO_SD_DISABLE_PIN),
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_ENABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&disable_conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure GPIO %d (SD disable): %s", GPIO_SD_DISABLE_PIN, esp_err_to_name(ret));
        return ret;
    }

    /* Onboard LED (GPIO 8): output, default OFF. ACTIVE-LOW on
     * this Super Mini (GPIO 8 low = LED on, high = off): the LED
     * anode goes to 3.3 V via a resistor, cathode to GPIO 8.
     * Must be configured here, not in power_rail_safe_state(),
     * which would force it back to a high-Z input. */
    gpio_config_t led_conf = {
        .pin_bit_mask = (1ULL << GPIO_STATUS_LED_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ret = gpio_config(&led_conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure GPIO %d (status LED): %s", GPIO_STATUS_LED_PIN, esp_err_to_name(ret));
        return ret;
    }
    gpio_set_level(GPIO_STATUS_LED_PIN, 1); /* active-low: HIGH = off */

    /* Drop the rail pins to high-Z with no pull-ups first thing, to
     * minimise the window after reset where strapping-pin defaults
     * (GPIO9 weak pull-up) are still in effect. */
    esp_err_t safe_ret = power_rail_safe_state();
    if (safe_ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enter safe state: %s", esp_err_to_name(safe_ret));
        return safe_ret;
    }

    adc_oneshot_unit_init_cfg_t unit_cfg = {
        .unit_id = ADC_UNIT_1,
        .ulp_mode = ADC_ULP_MODE_DISABLE,
    };
    ret = adc_oneshot_new_unit(&unit_cfg, &s_adc_handle);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_new_unit failed: %s", esp_err_to_name(ret));
        return ret;
    }

    adc_oneshot_chan_cfg_t chan_cfg = {
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    ret = adc_oneshot_config_channel(s_adc_handle, ADC_CHANNEL_0, &chan_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_config_channel failed: %s", esp_err_to_name(ret));
        return ret;
    }

#if ADC_CALI_LINE_FITTING_SUPPORTED
    adc_cali_line_fitting_config_t cali_cfg = {
        .unit_id = ADC_UNIT_1,
        .atten = ADC_ATTEN_DB_12,
        .bitwidth = ADC_BITWIDTH_12,
    };
    ret = adc_cali_create_scheme_line_fitting(&cali_cfg, &s_cali_handle);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Line-fitting calibration unavailable (%s); falling back to uncalibrated conversion",
                 esp_err_to_name(ret));
        s_cali_handle = NULL;
    }
#endif
    return ESP_OK;
}

bool sd_write_disabled(void) {
    return gpio_get_level(GPIO_SD_DISABLE_PIN) == 1;
}

void status_led_set(bool on) {
    /* Active-low LED: drive LOW to light it, HIGH to turn it off. */
    gpio_set_level(GPIO_STATUS_LED_PIN, on ? 0 : 1);
}

/* One on/off pulse, then leave the LED off. */
static void status_led_pulse(uint32_t on_ms, uint32_t off_ms) {
    status_led_set(true);
    vTaskDelay(pdMS_TO_TICKS(on_ms));
    status_led_set(false);
    if (off_ms > 0) vTaskDelay(pdMS_TO_TICKS(off_ms));
}

void status_led_pattern(status_led_pattern_t pattern) {
    if (!config_status_led_indicators()) return;
    /* Fast = 120 ms on / 120 ms off; slow = 350 / 350; long = 700 / 300.
     * The counts/timings are the code: see status_led_pattern_t. */
    switch (pattern) {
        case STATUS_LED_UPDATE_INSTALLED:
            for (int i = 0; i < 3; i++) status_led_pulse(120, 120);
            break;
        case STATUS_LED_NEW_LOG:
            for (int i = 0; i < 2; i++) status_led_pulse(120, 120);
            break;
        case STATUS_LED_PERIPHERAL_FAIL:
            for (int i = 0; i < 4; i++) status_led_pulse(350, 350);
            break;
        case STATUS_LED_SD_FAIL:
            for (int i = 0; i < 6; i++) status_led_pulse(120, 120);
            break;
        case STATUS_LED_BATTERY_LOW:
            for (int i = 0; i < 2; i++) status_led_pulse(700, 300);
            break;
        case STATUS_LED_WRITE_FAIL:
            status_led_pulse(700, 0);
            break;
        case STATUS_LED_CHECK_IN:
            for (int i = 0; i < 3; i++) status_led_pulse(350, 350);
            break;
    }
    status_led_set(false);
}

esp_err_t power_rail_on(void) {
    ESP_LOGI(TAG, "Powering on Load Rail...");
    esp_err_t ret = gpio_set_level(GPIO_LOAD_RAIL_PIN, 1);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to drive GPIO %d high: %s", GPIO_LOAD_RAIL_PIN, esp_err_to_name(ret));
        return ret;
    }
    vTaskDelay(pdMS_TO_TICKS(LOAD_RAIL_STABILIZATION_MS));
    return ESP_OK;
}

esp_err_t power_rail_off(void) {
    ESP_LOGI(TAG, "Powering off Load Rail...");
    gpio_set_level(GPIO_LOAD_RAIL_PIN, 0);
    /* Rail is now unpowered: drop the signal pins to high-Z with no
     * pull-ups so nothing can back-feed current into the dead rail. */
    esp_err_t ret = power_rail_safe_state();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to enter safe state: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t power_rail_safe_state(void) {
    static const gpio_num_t rail_pins[] = {
        GPIO_SD_MOSI_PIN, GPIO_SD_MISO_PIN, GPIO_SD_SCK_PIN, GPIO_SD_CS_PIN,
        GPIO_I2C_SDA_PIN, GPIO_I2C_SCL_PIN,
        /* Legacy I2C SDA (GPIO 9): keep it high-Z with no pull-ups
         * too, so a stray wire to the old I2C wiring cannot affect
         * boot. GPIO 8 is NOT here: it is the status LED output. */
        GPIO_LEGACY_I2C_SDA_PIN,
    };
    uint64_t mask = 0;
    for (size_t i = 0; i < sizeof(rail_pins) / sizeof(rail_pins[0]); i++) {
        mask |= (1ULL << rail_pins[i]);
    }
    gpio_config_t io_conf = {
        .pin_bit_mask = mask,
        .mode = GPIO_MODE_INPUT, /* high-Z: no driving, no pull-ups */
        .pull_up_en = GPIO_PULLUP_DISABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&io_conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to configure rail pins safe state: %s", esp_err_to_name(ret));
        return ret;
    }
    /* Belt and braces: explicit per-pin disables in case a driver left
     * a pull enabled on any of these pins. */
    for (size_t i = 0; i < sizeof(rail_pins) / sizeof(rail_pins[0]); i++) {
        gpio_pullup_dis(rail_pins[i]);
        gpio_pulldown_dis(rail_pins[i]);
    }
    /* Readback for diagnosis: with no pull-ups and no external source
     * these should read 0 (or float). A 1 here means something is still
     * driving/pulling the line up. */
    ESP_LOGI(TAG, "Safe state levels: MOSI=%d MISO=%d SCK=%d CS=%d SDA=%d SCL=%d",
             gpio_get_level(GPIO_SD_MOSI_PIN), gpio_get_level(GPIO_SD_MISO_PIN),
             gpio_get_level(GPIO_SD_SCK_PIN), gpio_get_level(GPIO_SD_CS_PIN),
             gpio_get_level(GPIO_I2C_SDA_PIN), gpio_get_level(GPIO_I2C_SCL_PIN));
    return ESP_OK;
}

float read_battery_voltage(void) {
    if (s_adc_handle == NULL) {
        ESP_LOGE(TAG, "ADC not initialized");
        return LOG_FAIL_VALUE;
    }

    int raw = 0;
    esp_err_t ret = adc_oneshot_read(s_adc_handle, ADC_CHANNEL_0, &raw);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "adc_oneshot_read failed: %s", esp_err_to_name(ret));
        return LOG_FAIL_VALUE;
    }

    float voltage_adc;
#if ADC_CALI_LINE_FITTING_SUPPORTED
    if (s_cali_handle != NULL) {
        int millivolts = 0;
        ret = adc_cali_raw_to_voltage(s_cali_handle, raw, &millivolts);
        if (ret != ESP_OK) {
            ESP_LOGW(TAG, "Calibration conversion failed (%s); using raw value", esp_err_to_name(ret));
            /* ADC_ATTEN_DB_12 full scale on ESP32-C3 is ~3.1 V, not
             * 3.3 V; using 3.3 over-reads by ~6.5% and would let a
             * sagging battery pass the min_battery_voltage guard. */
            voltage_adc = (raw * 3.1f) / 4095.0f;
        } else {
            voltage_adc = millivolts / 1000.0f;
        }
    } else
#endif
    {
        voltage_adc = (raw * 3.1f) / 4095.0f;
    }

    float battery_voltage = voltage_adc * BATTERY_DIVIDER_RATIO;
    ESP_LOGI(TAG, "ADC raw: %d, pin: %.2f V, battery: %.2f V", raw, voltage_adc, battery_voltage);
    return battery_voltage;
}
