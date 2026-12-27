idf_component_register(SRCS "config_manager.c" "event_log.c" "main.c" "power_management.c" "sensor_manager.c" "sd_card_manager.c" "rtc_manager.c"
                    INCLUDE_DIRS "."
                    REQUIRES esp_driver_i2c esp_driver_gpio esp_driver_spi esp_driver_sdmmc esp_driver_sdspi fatfs esp_adc log freertos esp_app_format esp_hw_support)