#pragma once

#include "esp_lcd_types.h"
#include "esp_lcd_touch.h"

#define SPI_CLK_PIN        12
#define SPI_MOSI_PIN       11
#define SPI_MISO_PIN       13
#define SPI_DC_PIN         6
#define SPI_RST_PIN        5
#define SPI_BK_LIGHT_PIN   7
#define SPI_LCD_CS_PIN     4 
#define SPI_TOUCH_CS_PIN   15
#define LCD_BK_LIGHT_OFF_LEVEL 0
#define LCD_BK_LIGHT_ON_LEVEL  !LCD_BK_LIGHT_OFF_LEVEL
#define SPI_LCD_HZ          40 * 1000 * 1000  // 40 MHz
#define SPI_HOST            SPI2_HOST
#define SPI_DMA_CH          SPI_DMA_CH_AUTO

#define SCREEN_WIDTH    320
#define SCREEN_HEIGHT   240

/**
 * @brief Initialize display driver (SPI bus + LCD panel)
 */
void display_driver_init(void);

esp_lcd_panel_handle_t display_driver_get_panel_handle(void);
esp_lcd_panel_io_handle_t display_driver_get_panel_io_handle(void);
esp_lcd_panel_io_handle_t display_driver_get_touch_io_handle(void);
esp_lcd_touch_handle_t display_driver_get_touch_handle(void);
void init_backlight(void);
void display_backlight_on(void);
void display_backlight_off(void);
