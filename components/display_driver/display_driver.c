#include <stdio.h>
#include <string.h>
#include "display_driver.h"
#include "lvgl_driver.h"
#include "esp_log.h"
#include "driver/spi_common.h"
#include "esp_lcd_io_spi.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_ili9341.h"
#include "esp_lcd_touch.h"
#include "esp_lcd_touch_xpt2046.h"

#define TAG "DISPLAY_DRIVER"

static esp_lcd_panel_io_handle_t s_lcd_io_handle = NULL;
static esp_lcd_panel_handle_t s_lcd_panel_handle = NULL;
static esp_lcd_panel_io_handle_t s_tp_io_handle = NULL;
static esp_lcd_touch_handle_t s_tp_touch_handle = NULL;

/* ------------------------------------------------------------------*/
/*  SPI 总线初始化                                                    */
/* ------------------------------------------------------------------*/
static esp_err_t display_driver_init_bus(void)
{
    const spi_bus_config_t bus_config = {
        .sclk_io_num = SPI_CLK_PIN,
        .mosi_io_num = SPI_MOSI_PIN,
        .miso_io_num = SPI_MISO_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = SCREEN_WIDTH * LVGL_DRAW_BUF_LINES * 2, // 每行像素数 * 行数 * 每像素字节数 (RGB565)
    };
    return spi_bus_initialize(SPI_HOST, &bus_config, SPI_DMA_CH);
}

/* ------------------------------------------------------------------ */
/*  LCD IO 接口（SPI）安装                                              */
/* ------------------------------------------------------------------ */
static esp_err_t display_driver_init_io(void)
{
    const esp_lcd_panel_io_spi_config_t io_config = {
        .dc_gpio_num = SPI_DC_PIN,
        .cs_gpio_num = SPI_LCD_CS_PIN,
        .pclk_hz = SPI_LCD_HZ,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
        .spi_mode = 0,
        .trans_queue_depth = 10,
        .on_color_trans_done = NULL,
        .user_ctx = NULL,
        .flags = {
            .dc_high_on_cmd = 0,
            .dc_low_on_param = 0,
        },
    };
    return esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)SPI_HOST,
                                    &io_config, &s_lcd_io_handle);
}

/* ------------------------------------------------------------------ */
/*  ILI9341 面板驱动安装                                                 */
/* ------------------------------------------------------------------ */
static esp_err_t display_driver_init_panel(void)
{
    const esp_lcd_panel_dev_config_t panel_config = {
        .reset_gpio_num = SPI_RST_PIN,
        .rgb_ele_order = LCD_RGB_ELEMENT_ORDER_BGR,
        .bits_per_pixel = 16,
        .flags = {
            .reset_active_high = 0,
        },
    };
    esp_err_t ret = esp_lcd_new_panel_ili9341(s_lcd_io_handle, &panel_config,
                                               &s_lcd_panel_handle);
    if (ret != ESP_OK) return ret;

    ret = esp_lcd_panel_reset(s_lcd_panel_handle);
    if (ret != ESP_OK) return ret;

    ret = esp_lcd_panel_init(s_lcd_panel_handle);
    if (ret != ESP_OK) return ret;

    ret =esp_lcd_panel_swap_xy(s_lcd_panel_handle, true);
    if (ret != ESP_OK) return ret;

    ret = esp_lcd_panel_disp_on_off(s_lcd_panel_handle, true);
    return ret;
}
/* ------------------------------------------------------------------ */
/*  XPT2046 触摸控制器安装                                               */
/* ------------------------------------------------------------------ */
static esp_err_t display_driver_init_touch(void)
{
    const esp_lcd_panel_io_spi_config_t tp_io_config =
        ESP_LCD_TOUCH_IO_SPI_XPT2046_CONFIG(SPI_TOUCH_CS_PIN);

    esp_err_t ret = esp_lcd_new_panel_io_spi(
        (esp_lcd_spi_bus_handle_t)SPI_HOST,
        &tp_io_config, &s_tp_io_handle);
    if (ret != ESP_OK) return ret;

    const esp_lcd_touch_config_t tp_cfg = {
        .x_max = SCREEN_HEIGHT,
        .y_max = SCREEN_WIDTH,
        .rst_gpio_num = -1,
        .int_gpio_num = -1,
        .flags = {
            .swap_xy = 1,
            .mirror_x = 0,
            .mirror_y = 1,
        },
    };

    ESP_LOGI(TAG, "Initialize touch controller XPT2046");
    return esp_lcd_touch_new_spi_xpt2046(s_tp_io_handle, &tp_cfg, &s_tp_touch_handle);
}
/* ------------------------------------------------------------------ */
/*  公开 API                                                           */
/* ------------------------------------------------------------------ */
void display_driver_init(void)
{
    ESP_LOGI(TAG, "初始化 SPI 总线");
    ESP_ERROR_CHECK(display_driver_init_bus());

    ESP_LOGI(TAG, "安装面板 IO");
    ESP_ERROR_CHECK(display_driver_init_io());

    ESP_LOGI(TAG, "安装 ILI9341 面板驱动");
    ESP_ERROR_CHECK(display_driver_init_panel());

    ESP_LOGI(TAG, "安装 XPT2046 触摸控制器");
    ESP_ERROR_CHECK(display_driver_init_touch());
    
    ESP_LOGI(TAG, "屏幕驱动初始化完成");
}
/*--------------------------------------------------------------------*
 *  背光 GPIO 初始化（先关闭背光）                                      *
 *--------------------------------------------------------------------*/
void init_backlight(void)
{
    const gpio_config_t bk_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << SPI_BK_LIGHT_PIN,
    };
    gpio_config(&bk_gpio_config);
}


esp_lcd_panel_handle_t display_driver_get_panel_handle(void)
{
    return s_lcd_panel_handle;
}

esp_lcd_panel_io_handle_t display_driver_get_panel_io_handle(void)
{
    return s_lcd_io_handle;
}
esp_lcd_panel_io_handle_t display_driver_get_touch_io_handle(void)
{
    return s_tp_io_handle;
}
esp_lcd_touch_handle_t display_driver_get_touch_handle(void)
{
    return s_tp_touch_handle;
}
void display_backlight_on(void)
{
    gpio_set_level(SPI_BK_LIGHT_PIN, LCD_BK_LIGHT_ON_LEVEL);
}
void display_backlight_off(void)
{
    gpio_set_level(SPI_BK_LIGHT_PIN, LCD_BK_LIGHT_OFF_LEVEL);
}
