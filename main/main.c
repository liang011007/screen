#include "display_driver.h"
#include "lvgl_driver.h"
#include "storage_driver.h"
#include "spiffs.h"
#include "ui.h"
#include "audio_driver.h"
#include "esp_log.h"

#define TAG "app"


void app_main(void)
{
    // spiffs_init();
    // storage_sdcard_init();
    // display_driver_init();
    // lvgl_init();
    // audio_init();
    sdcard_init();
   
    // lvgl_port_lock();
    // ui_init();
    // lvgl_port_unlock();
}
