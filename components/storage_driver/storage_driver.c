#include <string.h>
#include "storage_driver.h"
#include <esp_vfs_fat.h>
#include <driver/sdspi_host.h>
#include <driver/spi_master.h>
#include <driver/gpio.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#define TAG "sdcard"
#define ASYNC_TASK_STACK_SIZE 4096
#define ASYNC_TASK_PRIORITY   5

static sdmmc_card_t *card = NULL;

static volatile bool sdcard_inited = false;
static esp_err_t    sdcard_init_result = ESP_FAIL;

/*--------------------------------------------------------------------*
 *  SPI 总线初始化                                                      *
 *--------------------------------------------------------------------*/
static esp_err_t init_spi_bus(void)
{
    const spi_bus_config_t bus_cfg = {
        .mosi_io_num = SDCARD_MOSI_PIN,
        .miso_io_num = SDCARD_MISO_PIN,
        .sclk_io_num = SDCARD_CLK_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = 4096,
    };

    esp_err_t ret = spi_bus_initialize(SDCARD_SPI_HOST, &bus_cfg, SPI_DMA_CH_AUTO);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPI 总线初始化失败");
    }
    return ret;
}

/*--------------------------------------------------------------------*
 *  FATFS 挂载                                                         *
 *--------------------------------------------------------------------*/
static esp_err_t mount_sdcard_fatfs(void)
{
    
    sdmmc_host_t host = SDSPI_HOST_DEFAULT();
    host.slot = SDCARD_SPI_HOST;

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