#pragma once

#include <esp_err.h>
#include <stdbool.h>

#define SDCARD_MOSI_PIN GPIO_NUM_12
#define SDCARD_MISO_PIN GPIO_NUM_11
#define SDCARD_CLK_PIN  GPIO_NUM_13
#define SDCARD_CS_PIN   GPIO_NUM_14
#define MOUNT_POINT     "/sdcard"
#define SDCARD_SPI_HOST SPI3_HOST

esp_err_t spiffs_init(void);

esp_err_t storage_sdcard_init(void);

esp_err_t storage_sdcard_init_async(void);

void     storage_sdcard_diagnose_spi(void);

bool     storage_sdcard_is_initialized(void);

esp_err_t storage_sdcard_get_init_result(void);