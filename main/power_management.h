#ifndef POWER_MANAGEMENT_H
#define POWER_MANAGEMENT_H

#include "esp_err.h"

/**
 * @brief Initializes the power management GPIOs.
 * 
 * @return esp_err_t ESP_OK on success, error code otherwise.
 */
esp_err_t power_mgmt_init(void);

/**
 * @brief Powers on the Load Rail (GPIO 5 HIGH).
 * 
 * @return esp_err_t ESP_OK on success, error code otherwise.
 */
esp_err_t power_rail_on(void);

/**
 * @brief Powers off the Load Rail (GPIO 5 LOW).
 * 
 * @return esp_err_t ESP_OK on success, error code otherwise.
 */
esp_err_t power_rail_off(void);

/**
 * @brief Puts every load-rail pin (SPI + I2C) into a high-impedance
 * input state with internal pull-ups/pull-downs disabled.
 *
 * Call while the load rail is OFF (at init and after power_rail_off) so
 * the ESP32-C3 cannot back-feed the unpowered SD card / sensors through
 * its pull-ups or by driving MOSI/SCK high. The bus drivers reconfigure
 * these pins when the rail is powered on.
 *
 * @return esp_err_t ESP_OK on success, error code otherwise.
 */
esp_err_t power_rail_safe_state(void);

/**
 * @brief True when the SD-write disable switch (GPIO_SD_DISABLE_PIN)
 * is connected to 3.3 V. Checked before the load rail is powered;
 * while high, main.c parks awake (LED lit, no mount/writes) and
 * polls this until the switch goes low, then resumes the cycle.
 */
bool sd_write_disabled(void);

/**
 * @brief Drive the onboard LED (GPIO_STATUS_LED_PIN, GPIO 8).
 * Lit while the SD-write disable switch is on.
 */
void status_led_set(bool on);

/**
 * @brief Reads the battery voltage via ADC.
 * 
 * @return float The measured voltage in Volts.
 */
float read_battery_voltage(void);

#endif // POWER_MANAGEMENT_H
