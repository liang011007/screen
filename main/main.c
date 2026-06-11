#include "display_driver.h"
#include "lvgl_driver.h"
#include "storage_driver.h"
#include "spiffs.h"
#include "ui.h"
#include "audio_driver.h"
#include "wifi.h"
#include <sys/dirent.h>
#include <unistd.h>
#include <dirent.h>
#include "esp_log.h"
#include "esp_heap_caps.h"

#define TAG "app"

/* ========== 提前加载字库（避免 ui_init 卡顿） ========== */
static void font_load_from_spiffs(void)
{
    ESP_LOGI(TAG, "Loading Chinese font from SPIFFS...");
    FILE *fs = fopen("/spiffs/cnfont20.bin", "rb");
    if (!fs) {
        ESP_LOGW(TAG, "Cannot open /spiffs/cnfont20.bin");
        return;
    }

    /* 获取文件大小 */
    fseek(fs, 0, SEEK_END);
    long fsize = ftell(fs);
    fseek(fs, 0, SEEK_SET);
    if (fsize <= 0) {
        ESP_LOGE(TAG, "Invalid font file size: %ld", fsize);
        fclose(fs);
        return;
    }

    /* 优先分配 SPIRAM，失败时回退到内部 RAM */
    bool font_in_spiram = true;
    void *font_buf = heap_caps_malloc(fsize, MALLOC_CAP_SPIRAM);
    if (!font_buf) {
        ESP_LOGW(TAG, "SPIRAM full, falling back to internal RAM");
        font_buf = heap_caps_malloc(fsize, MALLOC_CAP_INTERNAL);
        font_in_spiram = false;
    }
    if (!font_buf) {
        ESP_LOGE(TAG, "Failed to allocate %ld bytes for font", fsize);
        fclose(fs);
        return;
    }

    /* 读取文件数据 */
    size_t bytes_read = fread(font_buf, 1, fsize, fs);
    fclose(fs);

    if (bytes_read != (size_t)fsize) {
        ESP_LOGE(TAG, "Read %zu/%ld bytes — font file may be corrupt", bytes_read, fsize);
        free(font_buf);
        return;
    }

    /* 创建 LVGL 字库 */
    ui_font_cnfont20 = lv_binfont_create_from_buffer(font_buf, fsize);
    if (!ui_font_cnfont20) {
        ESP_LOGE(TAG, "lv_binfont_create_from_buffer failed");
        free(font_buf);
        return;
    }

    ESP_LOGI(TAG, "Chinese font loaded (%ld bytes, %s)",
             fsize, font_in_spiram ? "SPIRAM" : "Internal RAM");
}


/* ========== 主入口 ========== */

void app_main(void)
{
    ESP_LOGI(TAG, "=== System Start ===");

    init_backlight();
    display_backlight_off();

    /* 基础硬件初始化 */
    sdcard_init();
    spiffs_init();
    display_driver_init();
    lvgl_init();

    /* 提前加载字库（在 splash 之前，避免 ui_init 时卡顿动画）*/
    lvgl_port_lock();
    font_load_from_spiffs();
    lvgl_port_unlock();

    /* 后台初始化（GIF 在 LVGL 后台线程继续播放）*/
    wifi_init();
    audio_init();

    /*  初始化 UI 页面（字库已加载，很快完成，几乎不卡顿动画）*/
    lvgl_port_lock();
    ui_init();
    lvgl_port_unlock();

    display_backlight_on(); /* 开背光 */

    ESP_LOGI(TAG, "All initialization done, waiting for boot animation to complete...");
}
