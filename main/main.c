#include "display_driver.h"
#include "lvgl_driver.h"
#include "storage_driver.h"
#include "ui.h"
#include "audio_driver.h"
#include "esp_log.h"

#define TAG "app"


void app_main(void)
{
    spiffs_init();
    display_driver_init();
    lvgl_init();
    audio_init();
    // storage_sdcard_diagnose_spi();
    
    // audio_play_mp3("/spiffs/sun.mp3");
    // // 异步初始化 SD 卡，不阻塞 UI 启动
    // esp_err_t ret = storage_sdcard_init_async();
    // if (ret != ESP_OK) {
    //     ESP_LOGE(TAG, "SD 卡异步初始化启动失败");
    // }

    lvgl_port_lock();
    ui_init();
    lvgl_port_unlock();
}
