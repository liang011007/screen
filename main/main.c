#include "display_driver.h"
#include "lvgl_driver.h"
#include "storage_driver.h"
#include "ui.h"
#include "esp_log.h"

#define TAG "app"

void app_main(void)
{
    display_driver_init();
    lvgl_init();

    // 异步初始化 SD 卡，不阻塞 UI 启动
    esp_err_t ret = storage_sdcard_init_async();
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SD 卡异步初始化启动失败");
    }

    lvgl_port_lock();
    ui_init();
    lvgl_port_unlock();


}
