idf_component_register(SRCS "display_driver.c" "lvgl_driver.c"
                    REQUIRES esp_driver_spi esp_lcd_ili9341 esp_lcd_touch_xpt2046 esp_lcd lvgl esp_timer esp_system
                    INCLUDE_DIRS "include")
