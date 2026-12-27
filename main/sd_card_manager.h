#ifndef SD_CARD_MANAGER_H
#define SD_CARD_MANAGER_H

#include "esp_err.h"
#include "sdmmc_cmd.h"
#include "sensor_manager.h"
#include <stdbool.h>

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
/* Writes the embedded tools/analyze.py to /sdcard/data/analyze.py
 * (only when missing or its content differs from the embedded
 * copy, so it costs nothing on ordinary wakes). Non-fatal:
 * callers log and continue. */
esp_err_t sd_card_ensure_analysis_script(void);

esp_err_t sd_card_write_entry(const log_entry_t *entry);

/**
 * @brief Unmounts the SD card and de-initializes SPI.
 * 
 * @return esp_err_t ESP_OK on success.
 */
/* True while the card is mounted (between sd_card_init() and
 * sd_card_deinit()). Debug utilities use this to refuse to run
 * against an unmounted card. */
bool sd_card_is_mounted(void);

/* Mounted card handle (for max_freq_khz etc.), or NULL. */
const sdmmc_card_t *sd_card_get_card(void);

esp_err_t sd_card_deinit(void);

#endif // SD_CARD_MANAGER_H
