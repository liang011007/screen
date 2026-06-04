idf_component_register(SRCS "storage_driver.c" "spiffs.c"
                    REQUIRES esp_driver_spi esp_driver_sdspi fatfs sdmmc spiffs driver
                    INCLUDE_DIRS "include")

