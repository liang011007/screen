idf_component_register(SRCS "storage_driver.c"
                    REQUIRES esp_driver_spi fatfs sdmmc driver spiffs
                    INCLUDE_DIRS "include")

