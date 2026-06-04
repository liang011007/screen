/*
 * spiffs.c
 *
 * SPIFFS 存储驱动，独立文件。
 * 挂载 "storage" 分区上的 SPIFFS 文件系统。
 */

#include "spiffs.h"
#include <esp_log.h>
#include "esp_spiffs.h"

#define TAG "spiffs"

esp_err_t spiffs_init(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path              = "/spiffs",
        .partition_label        = "storage",
        .max_files              = 5,
        .format_if_mount_failed = true,
    };

    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPIFFS 初始化失败");
        return ret;
    }

    if (esp_spiffs_mounted(conf.partition_label)) {
        ESP_LOGI(TAG, "SPIFFS 已挂载");
    } else {
        ESP_LOGE(TAG, "SPIFFS 未挂载");
        return ESP_FAIL;
    }

    size_t total = 0, used = 0;
    ret = esp_spiffs_info(conf.partition_label, &total, &used);
    if (ret == ESP_OK) {
        ESP_LOGI(TAG, "SPIFFS 总容量: %zu KB, 已用: %zu KB",
                 total / 1024, used / 1024);
    }
    return ESP_OK;
}
