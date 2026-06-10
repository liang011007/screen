#include "display_driver.h"
#include "lvgl_driver.h"
#include "storage_driver.h"
#include "spiffs.h"
#include "ui.h"
#include "audio_driver.h"
#include "esp_log.h"
#include <stdio.h>
#include <string.h>
#include <sys/dirent.h>
#include <unistd.h>
#include <dirent.h>

#define TAG "app"

void app_main(void)
{
   
    init_backlight();
    display_backlight_off();
    sdcard_init();
    spiffs_init();
    display_driver_init();
    lvgl_init();
    audio_init();

    lvgl_port_lock();
    ui_init();
    lvgl_port_unlock();

    display_backlight_on();
    

}
