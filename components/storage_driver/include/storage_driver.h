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

esp_err_t sd_send_cmd(uint8_t cmd_index, uint32_t arg, uint8_t *rx, size_t rx_data_len);
/**
 * @brief 同步初始化 SD 卡（阻塞直至挂载完成）
 */
esp_err_t sdcard_init(void);







