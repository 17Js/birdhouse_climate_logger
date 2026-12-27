#ifndef SD_CARD_MANAGER_H
#define SD_CARD_MANAGER_H

#include "esp_err.h"
#include "sensor_manager.h"

/**
 * @brief Initializes SD card via SPI and mounts filesystem.
 * 
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t sd_card_init(void);

/**
 * @brief Writes a log entry to the SD card.
 * 
 * @param entry The entry to write.
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t sd_card_write_entry(const log_entry_t *entry);

/**
 * @brief Unmounts the SD card and de-initializes SPI.
 * 
 * @return esp_err_t ESP_OK on success.
 */
esp_err_t sd_card_deinit(void);

#endif // SD_CARD_MANAGER_H
