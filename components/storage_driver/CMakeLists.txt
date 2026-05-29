idf_component_register(SRCS "storage_driver.c"
                    REQUIRES esp_driver_spi fatfs sdmmc driver
                    INCLUDE_DIRS "include")
