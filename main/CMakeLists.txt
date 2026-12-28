idf_component_register(SRCS "config_manager.c" "debug_console.c" "event_log.c" "main.c" "ota_manager.c" "power_management.c" "sensor_manager.c" "sd_card_manager.c" "rtc_manager.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_spi esp_driver_sdmmc esp_driver_sdspi fatfs esp_adc log freertos esp_app_format esp_hw_support esp_timer app_update
                    EMBED_TXTFILES "../tools/analyze.py")