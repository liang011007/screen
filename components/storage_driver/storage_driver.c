#include "storage_driver.h"
#include <string.h>
#include <esp_log.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <esp_vfs_fat.h>
#include "diskio_impl.h"
#include "esp_err.h"
#include <ff.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <stdlib.h>

#define TAG "sdcard"

/* ------------------------------------------------------------------ *
 *  静态状态                                                           *
 * ------------------------------------------------------------------ */
static spi_device_handle_t s_spi_device = NULL;
static FATFS *s_fs = NULL;

static struct {
    bool     is_sdhc;
    uint32_t sector_count;
    uint16_t sector_size;
} s_sd_info;

static bool s_sd_inited = false;

/* ================================================================== *
 *  底层 SPI 工具                                                      *
 * ================================================================== */

/* 等待数据令牌 0xFE（调用前需已 acquire 总线） */
static esp_err_t sd_wait_data_token(void)
{
    uint8_t rx;
    int timeout = 10000;
    while (timeout--) {
        spi_transaction_t t = {
            .length    = 1 * 8,
            .tx_buffer = &(uint8_t){0xFF},
            .rxlength  = 1 * 8,
            .rx_buffer = &rx,
        };
        spi_device_transmit(s_spi_device, &t);
        if (rx == 0xFE) return ESP_OK;
        if ((timeout % 100) == 0) taskYIELD();   /* 每 100 次让出 CPU，避免饿死低优先级任务 */
    }
    return ESP_ERR_TIMEOUT;
}

/* ------------------------------------------------------------------ *
 *  发命令，48 字节一次性事务                                          *
 * ------------------------------------------------------------------ */
esp_err_t sd_send_cmd(uint8_t cmd_index, uint32_t arg, uint8_t *rx, size_t rx_data_len)
{
    uint8_t tx_buf[48], rx_buf[48];

    tx_buf[0] = 0x40 | cmd_index;
    tx_buf[1] = (arg >> 24) & 0xFF;
    tx_buf[2] = (arg >> 16) & 0xFF;
    tx_buf[3] = (arg >>  8) & 0xFF;
    tx_buf[4] = arg & 0xFF;
    switch (cmd_index) {
        case  0: tx_buf[5] = 0x95; break;
        case  8: tx_buf[5] = 0x87; break;
        default: tx_buf[5] = 0x01; break;
    }
    memset(tx_buf + 6, 0xFF, sizeof(tx_buf) - 6);

    spi_transaction_t t = {
        .length    = sizeof(tx_buf) * 8,
        .tx_buffer = tx_buf,
        .rx_buffer = rx_buf,
    };

    esp_err_t ret = spi_device_transmit(s_spi_device, &t);
    if (ret != ESP_OK || rx_data_len == 0) return ret;

    int r1_index = -1;
    for (size_t i = 6; i < sizeof(tx_buf); i++)
        if ((rx_buf[i] & 0x80) == 0) { r1_index = i; break; }
    if (r1_index < 0) return ESP_FAIL;

    rx[0] = rx_buf[r1_index];
    size_t di = r1_index + 1;
    while (di < sizeof(tx_buf) && rx_buf[di] == 0xFF) di++;
    size_t cp = rx_data_len - 1;
    if (cp > sizeof(tx_buf) - di) cp = sizeof(tx_buf) - di;
    if (cp > 0) memcpy(rx + 1, rx_buf + di, cp);
    return ESP_OK;
}

/* ================================================================== *
 *  数据块读写                                                         *
 * ================================================================== */

/* ------------------------------------------------------------------ *
 *  读写 — 持锁批量执行 CMD17 / CMD24                                  *
 * ------------------------------------------------------------------ */

/* 持锁批量读 CMD17 */
static esp_err_t sd_read_blocks(uint32_t sector, uint8_t *buf, uint32_t count)
{
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    esp_err_t ret = ESP_OK;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t addr = s_sd_info.is_sdhc ? sector + i : (sector + i) * s_sd_info.sector_size;

        uint8_t r1;
        ret = sd_send_cmd(17, addr, &r1, 1);
        if (ret != ESP_OK || r1 != 0x00) { ret = ESP_FAIL; break; }

        ret = sd_wait_data_token();
        if (ret != ESP_OK) break;

        size_t sz = s_sd_info.sector_size + 2;
        uint8_t *dummy = heap_caps_malloc(sz, MALLOC_CAP_DMA);
        uint8_t *rd    = heap_caps_malloc(sz, MALLOC_CAP_DMA);
        if (!dummy || !rd) { free(dummy); free(rd); ret = ESP_ERR_NO_MEM; break; }
        memset(dummy, 0xFF, sz);

        spi_transaction_t t = { .length = sz * 8, .tx_buffer = dummy, .rxlength = sz * 8, .rx_buffer = rd };
        ret = spi_device_transmit(s_spi_device, &t);
        if (ret == ESP_OK) memcpy(buf + i * s_sd_info.sector_size, rd, s_sd_info.sector_size);
        free(dummy); free(rd);
        if (ret != ESP_OK) break;
    }

    spi_device_release_bus(s_spi_device);
    return ret;
}

/* 持锁批量写 CMD24 */
static esp_err_t sd_write_blocks(uint32_t sector, const uint8_t *buf, uint32_t count)
{
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    esp_err_t ret = ESP_OK;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t addr = s_sd_info.is_sdhc ? sector + i : (sector + i) * s_sd_info.sector_size;

        uint8_t r1;
        ret = sd_send_cmd(24, addr, &r1, 1);
        if (ret != ESP_OK || r1 != 0x00) { ret = ESP_FAIL; break; }

        size_t sz = s_sd_info.sector_size + 3;
        uint8_t *tx = heap_caps_malloc(sz, MALLOC_CAP_DMA);
        if (!tx) { ret = ESP_ERR_NO_MEM; break; }
        tx[0] = 0xFE;
        memcpy(tx + 1, buf + i * s_sd_info.sector_size, s_sd_info.sector_size);
        tx[s_sd_info.sector_size + 1] = 0xFF;
        tx[s_sd_info.sector_size + 2] = 0xFF;

        spi_transaction_t t = { .length = sz * 8, .tx_buffer = tx };
        ret = spi_device_transmit(s_spi_device, &t); free(tx);
        if (ret != ESP_OK) break;

        uint8_t dr;
        t.length = 1 * 8; t.tx_buffer = &(uint8_t){0xFF}; t.rxlength = 1 * 8; t.rx_buffer = &dr;
        spi_device_transmit(s_spi_device, &t);
        if ((dr & 0x1F) != 0x05) {
            ESP_LOGE(TAG, "写拒绝 data_resp=0x%02x block=%lu", dr, (unsigned long)(sector + i));
            ret = ESP_FAIL; break;
        }

        int busy = 100000;
        while (busy--) {
            t.length = 1 * 8; t.tx_buffer = &(uint8_t){0xFF}; t.rxlength = 1 * 8; t.rx_buffer = &r1;
            spi_device_transmit(s_spi_device, &t);
            if (r1 == 0xFF) break;
        }
        if (busy <= 0) { ret = ESP_ERR_TIMEOUT; break; }
    }

    spi_device_release_bus(s_spi_device);
    return ret;
}

/* ================================================================== *
 *  SD 协议命令（各步骤独立）                                           *
 * ================================================================== */

static esp_err_t sd_cmd_go_idle(void)
{
    uint8_t rx;
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    esp_err_t ret = sd_send_cmd(0, 0, &rx, 1);
    spi_device_release_bus(s_spi_device);
    if (ret != ESP_OK || rx != 0x01) { ESP_LOGE(TAG, "CMD0 失败 R1=0x%02x", rx); return ESP_FAIL; }
    ESP_LOGI(TAG, "CMD0 OK, Idle");
    return ESP_OK;
}

static esp_err_t sd_cmd_send_if_cond(void)
{
    uint8_t buf[5];
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    esp_err_t ret = sd_send_cmd(8, 0x000001AA, buf, 5);
    spi_device_release_bus(s_spi_device);
    if (ret != ESP_OK) return ret;
    if (buf[0] & 0x04) { ESP_LOGW(TAG, "CMD8 非法命令, 可能 SDSC v1.x"); return ESP_OK; }
    if (buf[0] != 0x01) { ESP_LOGE(TAG, "CMD8 失败 R1=0x%02x", buf[0]); return ESP_FAIL; }
    ESP_LOGI(TAG, "CMD8 OK %02X%02X%02X%02X%02X", buf[0],buf[1],buf[2],buf[3],buf[4]);
    return ESP_OK;
}

static esp_err_t sd_cmd_send_op_cond(void)
{
    uint8_t rx; int tmo = 1000;
    while (tmo--) {
        spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
        esp_err_t ret = sd_send_cmd(55, 0, &rx, 1);
        spi_device_release_bus(s_spi_device);
        if (ret != ESP_OK) return ret;

        spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
        ret = sd_send_cmd(41, 0x40000000, &rx, 1);
        spi_device_release_bus(s_spi_device);
        if (ret != ESP_OK) return ret;

        if (rx == 0x00) { ESP_LOGI(TAG, "ACMD41 OK"); return ESP_OK; }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGE(TAG, "ACMD41 超时"); return ESP_ERR_TIMEOUT;
}

static esp_err_t sd_cmd_read_ocr(void)
{
    uint8_t buf[5];
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    esp_err_t ret = sd_send_cmd(58, 0, buf, 5);
    spi_device_release_bus(s_spi_device);
    if (ret != ESP_OK) return ret;
    if (buf[0] != 0x00) { ESP_LOGE(TAG, "CMD58 失败 R1=0x%02x", buf[0]); return ESP_FAIL; }
    s_sd_info.is_sdhc = (buf[1] & 0x40) != 0; s_sd_info.sector_size = 512;
    ESP_LOGI(TAG, "CMD58 OK OCR=%02X%02X%02X%02X 类型:%s",
             buf[1],buf[2],buf[3],buf[4], s_sd_info.is_sdhc ? "SDHC/SDXC" : "SDSC");
    return ESP_OK;
}

static esp_err_t sd_cmd_read_csd(void)
{
    uint8_t raw[18];
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    esp_err_t ret = sd_send_cmd(9, 0, raw, sizeof(raw));
    spi_device_release_bus(s_spi_device);
    if (ret != ESP_OK || raw[0] != 0x00) { ESP_LOGE(TAG, "CMD9 失败 R1=0x%02x", raw[0]); return ESP_FAIL; }

    uint8_t *csd = NULL;
    for (int i = 1; i < (int)sizeof(raw) - 16; i++)
        if (raw[i] == 0xFE) { csd = raw + i + 1; break; }
    if (!csd) { ESP_LOGE(TAG, "CMD9 无 0xFE 令牌"); return ESP_FAIL; }

    if (s_sd_info.is_sdhc) {
        uint32_t c = ((uint32_t)(csd[7] & 0x3F) << 16) | ((uint32_t)csd[8] << 8) | csd[9];
        s_sd_info.sector_count = (c + 1) * 1024;
    } else {
        uint32_t c = ((uint32_t)(csd[6] & 0x03) << 10) | ((uint32_t)csd[7] << 2) | ((csd[8] & 0xC0) >> 6);
        uint8_t m = ((csd[9] & 0x03) << 1) | ((csd[10] & 0x80) >> 7);
        s_sd_info.sector_count = (c + 1) * (1 << (m + 2));
    }
    return ESP_OK;
}

static esp_err_t sd_switch_high_speed(void)
{
    ESP_LOGI(TAG, "切 20 MHz ...");
    ESP_ERROR_CHECK(spi_bus_remove_device(s_spi_device));
    spi_device_interface_config_t cfg = {
        .clock_speed_hz = 20 * 1000 * 1000, .mode = 0,
        .spics_io_num = SDCARD_CS_PIN, .queue_size = 7,
    };
    return spi_bus_add_device(SDCARD_SPI_HOST, &cfg, &s_spi_device);
}

/* ================================================================== *
 *  ff_diskio_impl_t 回调                                              *
 * ================================================================== */

static DSTATUS ff_sd_init(BYTE pdrv)
{
    ESP_LOGI(TAG, "ff_sd_init ...");
    if (sd_cmd_go_idle()      != ESP_OK) return STA_NOINIT;
    if (sd_cmd_send_if_cond() != ESP_OK) return STA_NOINIT;
    if (sd_cmd_send_op_cond() != ESP_OK) return STA_NOINIT;
    if (sd_cmd_read_ocr()     != ESP_OK) return STA_NOINIT;
    if (sd_cmd_read_csd()     != ESP_OK) return STA_NOINIT;

    ESP_LOGI(TAG, "===== 类型:%s %lu MB =====",
             s_sd_info.is_sdhc ? "SDHC/SDXC" : "SDSC",
             (unsigned long)(s_sd_info.sector_count * s_sd_info.sector_size / (1024*1024)));
    if (sd_switch_high_speed() != ESP_OK) return STA_NOINIT;
    s_sd_inited = true;
    return 0;
}

static DSTATUS ff_sd_status(BYTE pdrv) 
{ 
    return s_sd_inited ? 0 : STA_NOINIT; 
}

static DRESULT ff_sd_read(BYTE pdrv, BYTE *buff, DWORD sector, UINT count)
{
    return (sd_read_blocks(sector, buff, count) == ESP_OK) ? RES_OK : RES_ERROR;
}

static DRESULT ff_sd_write(BYTE pdrv, const BYTE *buff, DWORD sector, UINT count)
{
    return (sd_write_blocks(sector, buff, count) == ESP_OK) ? RES_OK : RES_ERROR;
}

static DRESULT ff_sd_ioctl(BYTE pdrv, BYTE cmd, void *buff)
{
    switch (cmd) {
        case CTRL_SYNC:        return RES_OK;
        case GET_SECTOR_COUNT: *((DWORD*)buff) = s_sd_info.sector_count; return RES_OK;
        case GET_SECTOR_SIZE:  *((WORD*)buff)  = s_sd_info.sector_size;  return RES_OK;
        case GET_BLOCK_SIZE:   *((DWORD*)buff) = 1;                       return RES_OK;
        default:               return RES_PARERR;
    }
}

static const ff_diskio_impl_t s_sd_diskio_impl = 
{
    .init = ff_sd_init, 
    .status = ff_sd_status,
    .read = ff_sd_read, 
    .write = ff_sd_write, 
    .ioctl = ff_sd_ioctl,
};

/* ================================================================== *
 *  SPI 总线初始化                                                      *
 * ================================================================== */

static esp_err_t init_spi_bus(void)
{
    gpio_config_t cs = {
        .pin_bit_mask = BIT64(SDCARD_CS_PIN), .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE, .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    gpio_config(&cs); gpio_set_level(SDCARD_CS_PIN, 1);

    spi_bus_config_t bus = {
        .mosi_io_num = SDCARD_MOSI_PIN, .miso_io_num = SDCARD_MISO_PIN,
        .sclk_io_num = SDCARD_CLK_PIN, .quadwp_io_num = -1, .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };
    esp_err_t ret = spi_bus_initialize(SDCARD_SPI_HOST, &bus, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) ESP_LOGE(TAG, "SPI 总线初始化失败");
    return ret;
}

/* ================================================================== *
 *  SD 卡初始化（公开 API）                                             *
 * ================================================================== */

esp_err_t sdcard_init(void)
{
    esp_err_t ret = init_spi_bus();
    if (ret != ESP_OK) return ret;

    spi_device_interface_config_t dev = {
        .clock_speed_hz = 400*1000, .mode = 0,
        .spics_io_num = SDCARD_CS_PIN, .queue_size = 7,
    };
    ret = spi_bus_add_device(SDCARD_SPI_HOST, &dev, &s_spi_device);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "SPI 设备添加失败"); return ret; }

    uint8_t p[10]; memset(p, 0xFF, sizeof(p));

    // CS 高电平下发送 80 个时钟脉冲，让 SD 卡完成上电初始化
    gpio_set_level(SDCARD_CS_PIN, 1);
    spi_device_acquire_bus(s_spi_device, portMAX_DELAY);
    for (int i = 0; i < 10; i++) {
        spi_transaction_t t = { .length = 1 * 8, .tx_buffer = &(uint8_t){0xFF} };
        spi_device_transmit(s_spi_device, &t);
    }
    spi_device_release_bus(s_spi_device);
    vTaskDelay(pdMS_TO_TICKS(10));  // 等待卡稳定

    esp_vfs_fat_conf_t vfs = { .base_path = MOUNT_POINT, .fat_drive = "", .max_files = 5 };
    ret = esp_vfs_fat_register(&vfs, &s_fs);
    if (ret != ESP_OK) { ESP_LOGE(TAG, "FATFS 注册失败"); return ret; }

    ff_diskio_register(0, &s_sd_diskio_impl);

    FRESULT fr = f_mount(s_fs, "", 1);
    if (fr != FR_OK) { ESP_LOGE(TAG, "f_mount 失败: %d", fr); return ESP_FAIL; }

    ESP_LOGI(TAG, "SD 卡挂载成功 → %s", MOUNT_POINT);
    return ESP_OK;
}

