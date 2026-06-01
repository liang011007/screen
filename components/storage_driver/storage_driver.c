#include <string.h>
#include "storage_driver.h"
#include <esp_vfs_fat.h>
#include <driver/sdspi_host.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esp_spiffs.h"
#include "hal/gpio_types.h"

#define TAG "sdcard"  
#define ASYNC_TASK_STACK_SIZE 4096
#define ASYNC_TASK_PRIORITY   5

static sdmmc_card_t *card = NULL;

static volatile bool sdcard_inited = false;
static esp_err_t    sdcard_init_result = ESP_FAIL;
static bool         spi_bus_inited = false;   /* SPI 总线是否已初始化 */


/*--------------------------------------------------------------------*
 *  SPI 总线初始化                                                      *
 *--------------------------------------------------------------------*/
static esp_err_t init_spi_bus(void)
{   
    if (spi_bus_inited) {
        return ESP_OK;  /* 已初始化过，跳过 */
    }

    const spi_bus_config_t bus_cfg = {
        .mosi_io_num = SDCARD_MOSI_PIN,
        .miso_io_num = SDCARD_MISO_PIN,
        .sclk_io_num = SDCARD_CLK_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };

    /* 低速初始化 SPI 总线，兼容老卡 */
    esp_err_t ret = spi_bus_initialize(SDCARD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI 总线初始化失败");
        return ret;
    }

    

    /* SPI 初始化会重设 GPIO，之后再设内部上拉 */
    // gpio_set_pull_mode(SDCARD_MOSI_PIN, GPIO_PULLUP_ONLY);
    // gpio_set_pull_mode(SDCARD_MISO_PIN, GPIO_PULLUP_ONLY);
    // gpio_set_pull_mode(SDCARD_CLK_PIN,  GPIO_PULLUP_ONLY);
    // gpio_set_pull_mode(SDCARD_CS_PIN,   GPIO_PULLUP_ONLY);
    gpio_dump_io_configuration(stdout, SOC_GPIO_VALID_GPIO_MASK);
    spi_bus_inited = true;
    return ESP_OK;
}

/*--------------------------------------------------------------------*
 *  SPI 诊断 — 初始化 SD 卡并读取 CID                                   *
 *--------------------------------------------------------------------*/
void storage_sdcard_diagnose_spi(void)
{
    esp_err_t ret = init_spi_bus();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI 总线初始化失败");
        return;
    }

    spi_device_handle_t spi;
    spi_device_interface_config_t dev = {
        .clock_speed_hz = 400 * 1000,
        .mode = 0,
        .spics_io_num = -1,
        .queue_size = 1,
    };
    ret = spi_bus_add_device(SDCARD_SPI_HOST, &dev, &spi);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "添加 SPI 设备失败");
        return;
    }

    uint8_t tx[32], rx[8];
    spi_transaction_t t = { .length = (6 + 2) * 8 };

    /* 上电延迟: 74+ 个空时钟 */
    memset(tx, 0xFF, 10);
    t.tx_buffer = tx; t.rx_buffer = rx; t.length = 10 * 8;
    gpio_set_level(SDCARD_CS_PIN, 1);
    spi_device_transmit(spi, &t);
    vTaskDelay(pdMS_TO_TICKS(1));

    /* CMD0: 进入 Idle 状态 */
    memset(&t, 0, sizeof(t));
    t.length = (6 + 2) * 8;
    memset(tx, 0x00, 8);
    tx[0] = 0x40; tx[5] = 0x95;
    t.tx_buffer = tx; t.rx_buffer = rx;
    gpio_set_level(SDCARD_CS_PIN, 0);
    spi_device_transmit(spi, &t);
    gpio_set_level(SDCARD_CS_PIN, 1);
    if (rx[6] != 0x01) { ESP_LOGE(TAG, "CMD0 失败"); goto cleanup; }
    vTaskDelay(pdMS_TO_TICKS(10));

    /* CMD8: 判断 SD 版本 */
    memset(&t, 0, sizeof(t));
    tx[0] = 0x48; tx[1] = 0x00; tx[2] = 0x00; tx[3] = 0x01; tx[4] = 0xAA; tx[5] = 0x87;
    t.length = (6 + 2) * 8;
    t.tx_buffer = tx; t.rx_buffer = rx;
    gpio_set_level(SDCARD_CS_PIN, 0);
    spi_device_transmit(spi, &t);
    gpio_set_level(SDCARD_CS_PIN, 1);
    bool is_v2 = (rx[6] == 0x01);
    vTaskDelay(pdMS_TO_TICKS(10));

    /* ACMD41 循环: 等待初始化完成 */
    for (int i = 0; i < 100; i++) {
        /* CMD55 */
        memset(tx, 0xFF, 8);
        tx[0] = 0x77;
        memset(rx, 0, 8);
        memset(&t, 0, sizeof(t));
        t.length = (6 + 2) * 8;
        t.tx_buffer = tx; t.rx_buffer = rx;
        gpio_set_level(SDCARD_CS_PIN, 0);
        spi_device_transmit(spi, &t);
        gpio_set_level(SDCARD_CS_PIN, 1);
        if (rx[6] != 0x01) continue;

        /* ACMD41 */
        memset(tx, 0xFF, 8);
        tx[0] = 0x69;
        tx[1] = is_v2 ? 0x40 : 0x00;
        memset(rx, 0, 8);
        memset(&t, 0, sizeof(t));
        t.length = (6 + 2) * 8;
        t.tx_buffer = tx; t.rx_buffer = rx;
        gpio_set_level(SDCARD_CS_PIN, 0);
        spi_device_transmit(spi, &t);
        gpio_set_level(SDCARD_CS_PIN, 1);

        if (rx[6] == 0x00) goto read_cid;
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    ESP_LOGE(TAG, "ACMD41 超时");
    goto cleanup;

read_cid:
    /* CMD10: 读取 CID */
    vTaskDelay(pdMS_TO_TICKS(10));
    memset(tx, 0xFF, 8);
    tx[0] = 0x4A;
    tx[5] = 0x00;
    uint8_t cid[24];
    memset(&t, 0, sizeof(t));
    t.length = (6 + 2) * 8;
    t.tx_buffer = tx; t.rx_buffer = cid;
    gpio_set_level(SDCARD_CS_PIN, 0);
    spi_device_transmit(spi, &t);

    memset(&t, 0, sizeof(t));
    t.length = 18 * 8;
    memset(tx, 0xFF, 18);
    memset(cid, 0, 18);
    t.tx_buffer = tx; t.rx_buffer = cid;
    spi_device_transmit(spi, &t);
    gpio_set_level(SDCARD_CS_PIN, 1);

    if (cid[0] == 0xFE) {
        ESP_LOGI(TAG, "CID: %02X %02X %02X %02X-%02X %02X %02X %02X"
                       " %02X %02X %02X %02X %02X %02X %02X %02X",
                 cid[1], cid[2], cid[3], cid[4], cid[5],
                 cid[6], cid[7], cid[8], cid[9], cid[10],
                 cid[11], cid[12], cid[13], cid[14], cid[15], cid[16]);
    }

cleanup:
    spi_bus_remove_device(spi);
}

/*--------------------------------------------------------------------*
 *  FATFS 挂载                                                         *
 *--------------------------------------------------------------------*/
static esp_err_t mount_sdcard_fatfs(void)
{
    
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SDCARD_SPI_HOST;
    host.max_freq_khz = 400;  /* SD 卡标准安全频率 */

    sdspi_device_config_t slot_cfg = SDSPI_DEVICE_CONFIG_DEFAULT();
    slot_cfg.gpio_cs = SDCARD_CS_PIN;
    slot_cfg.host_id = SDCARD_SPI_HOST;

    const esp_vfs_fat_mount_config_t mount_cfg = {
        .format_if_mount_failed = true,
        .max_files = 5,
        .allocation_unit_size = 16 * 1024,
    };

    esp_err_t ret = esp_vfs_fat_sdspi_mount(MOUNT_POINT, &host, &slot_cfg,
                                            &mount_cfg, &card);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD 卡挂载失败 (错误码: 0x%x)", ret);
    }
    return ret;
}

/*--------------------------------------------------------------------*
 *  打印 SD 卡信息                                                      *
 *--------------------------------------------------------------------*/
static void print_card_info(void)
{

    ESP_LOGI(TAG, "SD 卡初始化成功");
    ESP_LOGI(TAG, "名称: %s", card->cid.name);
    // ESP_LOGI(TAG, "容量: %llu MB", (unsigned long long)(card->capacity / (1024 * 1024)));
    ESP_LOGI(TAG, "速度: %d MHz", card->max_freq_khz / 1000);
}

/*--------------------------------------------------------------------*
 *  异步初始化任务                                                      *
 *--------------------------------------------------------------------*/
static void sdcard_init_task(void *arg)
{
    ESP_LOGI(TAG, "后台初始化任务启动...");

    sdcard_init_result = init_spi_bus();
    if (sdcard_init_result != ESP_OK) {
        sdcard_inited = true;
        ESP_LOGE(TAG, "后台初始化失败: SPI 总线");
        vTaskDelete(NULL);
        return;
    }

    sdcard_init_result = mount_sdcard_fatfs();
    if (sdcard_init_result != ESP_OK) {
        sdcard_inited = true;
        ESP_LOGE(TAG, "后台初始化失败: SD 卡挂载");
        vTaskDelete(NULL);
        return;
    }

    print_card_info();
    sdcard_inited = true;
    ESP_LOGI(TAG, "后台初始化完成");
    vTaskDelete(NULL);
}

/*====================================================================*
 *                          公开 API                                   *
 *====================================================================*/

esp_err_t spiffs_init(void)
{
    esp_err_t ret;
    esp_vfs_spiffs_conf_t conf = {
        .base_path            = "/spiffs",
        .partition_label      = "storage",
        .max_files            = 5,
        .format_if_mount_failed = true,
    };

    ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPIFFS 初始化失败");
    }
    if(esp_spiffs_mounted(conf.partition_label)) {
        ESP_LOGI(TAG, "SPIFFS 已挂载");
    }else {
        ESP_LOGE(TAG, "SPIFFS 未挂载");
    }

    size_t total = 0, used = 0;
    ret = esp_spiffs_info(conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "SPIFFS 总容量: %zu KB, 已用: %zu KB", total / 1024, used / 1024);
    }
    
    return ret;
}

esp_err_t storage_sdcard_init(void)
{
    esp_err_t ret;

    ret = init_spi_bus();
    if (ret != ESP_OK) return ret;

    ret = mount_sdcard_fatfs();
    if (ret != ESP_OK) return ret;

    print_card_info();
    return ESP_OK;
}

/*--------------------------------------------------------------------*
 *  异步初始化 - 立即返回，后台执行                                      *
 *--------------------------------------------------------------------*/
esp_err_t storage_sdcard_init_async(void)
{
    if (sdcard_inited) {
        return ESP_ERR_INVALID_STATE;
    }

    BaseType_t ret = xTaskCreate(sdcard_init_task, "sdcard_init",
                                 ASYNC_TASK_STACK_SIZE, NULL,
                                 ASYNC_TASK_PRIORITY, NULL);
    if (ret != pdPASS) {
        ESP_LOGE(TAG, "创建异步初始化任务失败");
        return ESP_ERR_NO_MEM;
    }

    ESP_LOGI(TAG, "异步初始化已启动");
    return ESP_OK;
}

/*--------------------------------------------------------------------*
 *  查询初始化是否完成                                                  *
 *--------------------------------------------------------------------*/
bool storage_sdcard_is_initialized(void)
{
    return sdcard_inited;
}

/*--------------------------------------------------------------------*
 *  获取初始化结果                                                      *
 *--------------------------------------------------------------------*/
esp_err_t storage_sdcard_get_init_result(void)
{
    if (!sdcard_inited) {
        return ESP_ERR_INVALID_STATE;
    }
    return sdcard_init_result;
}