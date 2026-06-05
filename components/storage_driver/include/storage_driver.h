#pragma once

#include <esp_err.h>
#include <stdbool.h>
#include <driver/gpio.h>
#include <driver/spi_master.h>

/* 引脚与挂载点定义 */
#define SDCARD_MISO_PIN    GPIO_NUM_16
#define SDCARD_MOSI_PIN    GPIO_NUM_17
#define SDCARD_CLK_PIN     GPIO_NUM_18
#define SDCARD_CS_PIN      GPIO_NUM_8
#define MOUNT_POINT        "/sdcard"
#define SDCARD_SPI_HOST    SPI3_HOST



esp_err_t sdcard_init(void);
 







