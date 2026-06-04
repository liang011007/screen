/*
 * storage_driver.c
 *
 * SD 卡 (SPI 模式) 存储驱动。
 * 支持同步初始化，含电源等待与重试机制。
 */

#include "storage_driver.h"
#include <string.h>
#include <esp_log.h>
#include <driver/sdspi_host.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <esp_vfs_fat.h>
#include <sdmmc_cmd.h>
#include "diskio_sdmmc.h"
#include <ff.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "sdcard"

/* 挂载重试次数 */
#define MOUNT_RETRY_MAX     3
/* 每次重试间隔 (ms) */
#define MOUNT_RETRY_DELAY_MS 100

/* ------------------------------------------------------------------ *
 *  静态状态                                                           *
 * ------------------------------------------------------------------ */
static sdmmc_card_t *s_card = NULL;    /* SD 卡信息结构体指针 */
static spi_device_handle_t s_spi_device = NULL;

/* ------------------------------------------------------------------ *
 *  SPI 总线初始化                                                     *
 * ------------------------------------------------------------------ */
static esp_err_t init_spi_bus(void)
{
    esp_err_t ret;
    /* 等待 SD 卡电源稳定 (上电后至少等待 100ms) */
    vTaskDelay(pdMS_TO_TICKS(200));

    /* 配置 CS 为推挽输出，初始高电平（片选无效） */
    const gpio_config_t cs_cfg = {
        .pin_bit_mask = BIT64(SDCARD_CS_PIN),
        .mode         = GPIO_MODE_OUTPUT,
        .pull_up_en   = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type    = GPIO_INTR_DISABLE,
    };
    gpio_config(&cs_cfg);
    gpio_set_level(SDCARD_CS_PIN, 1);

    /* 初始化 SPI 总线 */
    const spi_bus_config_t bus_cfg = {
        .mosi_io_num     = SDCARD_MOSI_PIN,
        .miso_io_num     = SDCARD_MISO_PIN,
        .sclk_io_num     = SDCARD_CLK_PIN,
        .quadwp_io_num   = -1,
        .quadhd_io_num   = -1,
        .max_transfer_sz = 4096,
    };

    ret = spi_bus_initialize(SDCARD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI 总线初始化失败");
    }

    return ret;
}

/* ------------------------------------------------------------------ *
 *  FATFS 挂载（卡已手动初始化，直接注册 I/O + 挂载）                  *
 * ------------------------------------------------------------------ */
static esp_err_t mount_sdcard_fatfs(void)
{
    esp_err_t ret;

    /* 1. 注册 FATFS 到 VFS */
    esp_vfs_fat_conf_t conf = {
        .max_files = 5,
        .base_path = MOUNT_POINT,
        .fat_drive = "",       /* 单驱动器，空字符串即可 */
    };
    ret = esp_vfs_fat_register(&conf, &s_fatfs);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "FATFS 注册失败, 错误码: %d", ret);
        return ret;
    }
    ESP_LOGI(TAG, "FATFS 注册成功");

    /* 2. 注册 SDMMC 磁盘 I/O（使用已手动初始化的卡） */
    ff_diskio_register_sdmmc(0, &s_card);

    /* 3. 挂载 FATFS 文件系统 */
    ret = f_mount(s_fatfs, "", 1);
    if (ret != FR_OK) {
        ESP_LOGE(TAG, "FATFS 挂载失败, 错误码: %d", ret);
        esp_vfs_fat_unregister_path(MOUNT_POINT);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "FATFS 挂载成功");

    return ESP_OK;
}



/* ================================================================== *
 *  公开 API                                                           *
 * ================================================================== */

/* ------------------------------------------------------------------ *
 *  发命令，一次读 rx_data_len 字节响应                                *
 *  rx_data_len = 0 → 只发不收                                        *
 *  rx_data_len = 1 → 只收 R1                                         *
 *  rx_data_len = N → 收 R1 + (N-1) 字节额外数据                      *
 * ------------------------------------------------------------------ */
esp_err_t sd_send_cmd(uint8_t cmd_index, uint32_t arg, uint8_t *rx, size_t rx_data_len)
{
    /* 构造 6 字节命令帧 */
    uint8_t cmd[6];
    cmd[0] = 0x40 | cmd_index;
    cmd[1] = (arg >> 24) & 0xFF;
    cmd[2] = (arg >> 16) & 0xFF;
    cmd[3] = (arg >>  8) & 0xFF;
    cmd[4] = arg & 0xFF;

    /* CRC — CMD0 和 CMD8 需要有效 CRC，其余命令 SPI 模式下忽略 */
    switch (cmd_index) {
        case  0: cmd[5] = 0x95; break;
        case  8: cmd[5] = 0x87; break;
        default: cmd[5] = 0x01; break;
    }

    spi_transaction_t t = {
        .length    = 6 * 8,
        .tx_buffer = cmd,
    };

    esp_err_t ret = spi_device_transmit(s_spi_device, &t);
    if (ret != ESP_OK) return ret;
    if (rx_data_len == 0) return ESP_OK;

    /* 一次读完：R1 可能出现在前 8 字节内，所以多读 8 字节确保覆盖 */
    size_t total = 8 + rx_data_len;
    uint8_t dummy[8 + 32];
    uint8_t rx_buf[8 + 32];
    memset(dummy, 0xFF, total);

    t.length    = total * 8;
    t.tx_buffer = dummy;
    t.rxlength  = total * 8;
    t.rx_buffer = rx_buf;
    ret = spi_device_transmit(s_spi_device, &t);
    if (ret != ESP_OK) return ret;

    /* 在前 8 字节中找 R1（最高位为 0），然后把整个响应拷出来 */
    rx[0] = 0xFF;
    for (int i = 0; i < 8 && i + rx_data_len <= total; i++) {
        if ((rx_buf[i] & 0x80) == 0) {
            memcpy(rx, rx_buf + i, rx_data_len);
            break;
        }
    }
    return ESP_OK;
}

/* ------------------------------------------------------------------ *
 *  SD卡初始化                                   *
 * ------------------------------------------------------------------ */
esp_err_t sdcard_init(void)
{
    esp_err_t ret;
    uint8_t  rx;

    /* ----  初始化 SPI 总线 ---- */
    ret = init_spi_bus();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI 总线初始化失败");
        return ret;
    }

    /* ---- 添加 SPI 设备 ---- */
    spi_device_interface_config_t dev_cfg = {
        .clock_speed_hz = 400 * 1000,  /* 400 kHz */
        .mode           = 0,
        .spics_io_num   = SDCARD_CS_PIN,
        .queue_size     = 7,
    };

    ret = spi_bus_add_device(SDCARD_SPI_HOST, &dev_cfg, &s_spi_device);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI 设备添加失败");
        return ret;
    }

    /* ---- 上电脉冲：至少 74 个时钟周期 ---- */
    uint8_t dummy[10];
    memset(dummy, 0xFF, sizeof(dummy));
    spi_transaction_t t = {
        .length    = sizeof(dummy) * 8,
        .tx_buffer = dummy,
    };
    spi_device_transmit(s_spi_device, &t);
    

    /* ----  CMD0 — 复位进入 SPI 模式 ---- */
    ESP_LOGI(TAG, "发送 CMD0 ...");
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    ret = sd_send_cmd(0, 0x00000000, &rx, 1);
    spi_device_release_bus(s_spi_device);
    if (ret != ESP_OK || rx != 0x01) {
        ESP_LOGE(TAG, "CMD0 失败, R1 = 0x%02x", rx);
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "CMD0 OK, 卡已进入 Idle 状态");

    /* ----  CMD8 — 探测 SDHC/SDXC ---- */
    ESP_LOGI(TAG, "发送 CMD8 ...");
    uint8_t cmd8_buf[5];  /* [R1 + 4 字节返回数据] */
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    ret = sd_send_cmd(8, 0x000001AA, cmd8_buf, 5);
    spi_device_release_bus(s_spi_device);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "CMD8 发送失败");
        return ESP_FAIL;
    }
    if (cmd8_buf[0] & 0x04) {
        ESP_LOGW(TAG, "CMD8 返回非法命令, 卡可能是 SDSC v1.x");
    } else if (cmd8_buf[0] != 0x01) {
        ESP_LOGE(TAG, "CMD8 失败, R1 = 0x%02x", cmd8_buf[0]);
        return ESP_FAIL;
    } else {
        ESP_LOGI(TAG, "CMD8 OK, 响应 = %02X %02X %02X %02X %02X",
                 cmd8_buf[0], cmd8_buf[1], cmd8_buf[2],
                 cmd8_buf[3], cmd8_buf[4]);
    }

    /* ---- CMD55 + ACMD41 — 初始化并协商电压 ---- */
    ESP_LOGI(TAG, "发送 CMD55 + ACMD41 ...");
    int timeout = 1000;
    while (timeout--) {
        spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
        ret = sd_send_cmd(55, 0x00000000, &rx, 1);
        spi_device_release_bus(s_spi_device);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "CMD55 失败");
            return ESP_FAIL;
        }

        spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
        ret = sd_send_cmd(41, 0x40000000, &rx, 1);
        spi_device_release_bus(s_spi_device);
        if (ret != ESP_OK) {
            ESP_LOGE(TAG, "ACMD41 失败");
            return ESP_FAIL;
        }

        if (rx == 0x00) {
            ESP_LOGI(TAG, "ACMD41 OK, 卡初始化完成");
            break;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }

    if (timeout <= 0) {
        ESP_LOGE(TAG, "ACMD41 超时, 卡未就绪");
        return ESP_FAIL;
    }

    /* ---- CMD58 — 读取 OCR 判断卡类型 ---- */
    uint8_t ocr_buf[5];  /* [R1 + 4 字节 OCR] */
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    ret = sd_send_cmd(58, 0x00000000, ocr_buf, 5);
    spi_device_release_bus(s_spi_device);

    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "CMD58 发送失败");
        return ESP_FAIL;
    } 
    if (ocr_buf[0] == 0x00) {
        bool is_sdhc = (ocr_buf[1] & 0x40) != 0;
        ESP_LOGI(TAG, "CMD58 OK, OCR = 0x%02x%02x%02x%02x, 类型: %s",
                 ocr_buf[1], ocr_buf[2], ocr_buf[3], ocr_buf[4],
                 is_sdhc ? "SDHC/SDXC" : "SDSC");
    } else {
        ESP_LOGE(TAG, "CMD58 失败, R1 = 0x%02x", ocr_buf[0]);
    }
    ESP_LOGI(TAG, "===== SD 卡初始化通过 =====");
    // ESP_LOGI(TAG, "切换 SPI 频率至 20 MHz ...");
    // ESP_ERROR_CHECK(spi_bus_remove_device(s_spi_device));
    // spi_device_interface_config_t high_speed_cfg = {
    //     .clock_speed_hz = 20 * 1000 * 1000,
    //     .mode           = 0,
    //     .spics_io_num   = SDCARD_CS_PIN,
    //     .queue_size     = 7,
    // };
    // ESP_ERROR_CHECK(spi_bus_add_device(SDCARD_SPI_HOST, &high_speed_cfg, &s_spi_device));

    mount_sdcard_fatfs();
    
    return ESP_OK;
}

