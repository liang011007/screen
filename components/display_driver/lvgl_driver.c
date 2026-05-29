#include "lvgl_driver.h"
#include "display_driver.h"

#include <assert.h>
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_heap_caps.h"
#include "esp_lcd_panel_ops.h"
#include "esp_lcd_panel_io.h"
#include "freertos/task.h"

#define TAG "LVGL_DRIVER"

static lv_display_t *display = NULL;
static _lock_t lvgl_api_lock;

/*====================================================================*
 *                      LVGL 端口函数 (线程安全)                        *
 *====================================================================*/
void lvgl_port_lock(void)
{
    _lock_acquire(&lvgl_api_lock);
}

void lvgl_port_unlock(void)
{
    _lock_release(&lvgl_api_lock);
}

/*====================================================================*
 *                       内部回调函数                                  *
 *====================================================================*/
/*--------------------------------------------------------------------*
 *  心跳定时器回调                                                      *
 *--------------------------------------------------------------------*/
static void increase_lvgl_tick(void *arg)
{
    (void)arg;
    lv_tick_inc(LVGL_TICK_PERIOD_MS);
}

/*--------------------------------------------------------------------*
 *  LVGL 刷新回调 — 将渲染 buffer 刷到 LCD                              *
 *--------------------------------------------------------------------*/
static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
    esp_lcd_panel_handle_t panel = lv_display_get_user_data(disp);
    uint32_t px_cnt = (area->x2 + 1 - area->x1) * (area->y2 + 1 - area->y1);
    lv_draw_sw_rgb565_swap(px_map, px_cnt);
    esp_lcd_panel_draw_bitmap(panel, area->x1, area->y1,
                              area->x2 + 1, area->y2 + 1, px_map);
}

/*--------------------------------------------------------------------*
 *  IO 传输完成通知 — 告知 LVGL 刷新完毕                                 *
 *--------------------------------------------------------------------*/
static bool notify_lvgl_flush_ready(esp_lcd_panel_io_handle_t panel_io,
                                    esp_lcd_panel_io_event_data_t *edata,
                                    void *user_ctx)
{
    (void)panel_io;
    (void)edata;
    lv_display_flush_ready((lv_display_t *)user_ctx);
    return false;
}

/*--------------------------------------------------------------------*
 *  触摸读取回调                                                        *
 *--------------------------------------------------------------------*/
static void lvgl_touch_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    esp_lcd_touch_point_data_t point;
    uint8_t cnt = 0;
    esp_lcd_touch_handle_t tp = lv_indev_get_user_data(indev);

    esp_err_t err = esp_lcd_touch_read_data(tp);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "触摸读取失败: %s", esp_err_to_name(err));
        data->state = LV_INDEV_STATE_RELEASED;
        return;
    }

    if (esp_lcd_touch_get_data(tp, &point, &cnt, 1) == ESP_OK && cnt > 0) {
        data->point.x = point.x;
        data->point.y = point.y;
        data->state = LV_INDEV_STATE_PRESSED;
        // ESP_LOGI(TAG, "触控点: x=%d, y=%d", point.x, point.y);
    } else {
        data->state = LV_INDEV_STATE_RELEASED;
    }
}

/*--------------------------------------------------------------------*
 *  LVGL 任务入口 — 循环调用 timer_handler                              *
 *--------------------------------------------------------------------*/
static void lvgl_port_task(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "启动 LVGL 任务循环...");
    while (1) {
        lvgl_port_lock();
        uint32_t delay_ms = lv_timer_handler();
        lvgl_port_unlock();

        if (delay_ms > 0) {
            vTaskDelay(pdMS_TO_TICKS(delay_ms));
        }
    }
}

/*====================================================================*
 *                      内部初始化辅助函数                              *
 *====================================================================*/
/*--------------------------------------------------------------------*
 *  背光 GPIO 初始化（先关闭背光）                                      *
 *--------------------------------------------------------------------*/
static void init_backlight(void)
{
    const gpio_config_t bk_gpio_config = {
        .mode = GPIO_MODE_OUTPUT,
        .pin_bit_mask = 1ULL << SPI_BK_LIGHT_PIN,
    };
    gpio_config(&bk_gpio_config);
    gpio_set_level(SPI_BK_LIGHT_PIN, LCD_BK_LIGHT_OFF_LEVEL);
}

/*--------------------------------------------------------------------*
 *  创建 LVGL 显示设备并分配双 buffer                                   *
 *--------------------------------------------------------------------*/
static void init_display_device(void)
{
    display = lv_display_create(SCREEN_WIDTH, SCREEN_HEIGHT);
    assert(display);
    lv_display_set_rotation(display, LV_DISPLAY_ROTATION_0);

    size_t buf_sz = SCREEN_HEIGHT * LVGL_DRAW_BUF_LINES * sizeof(uint16_t);
    void *buf1 = heap_caps_malloc(buf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
    void *buf2 = heap_caps_malloc(buf_sz, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);

    if (!buf1 || !buf2) {
        ESP_LOGE(TAG, "绘制 buffer 分配失败");
        assert(0);
    }

    lv_display_set_buffers(display, buf1, buf2, buf_sz, LV_DISPLAY_RENDER_MODE_PARTIAL);

    esp_lcd_panel_handle_t panel = display_driver_get_panel_handle();
    lv_display_set_user_data(display, panel);
    lv_display_set_color_format(display, LV_COLOR_FORMAT_RGB565);
    lv_display_set_flush_cb(display, lvgl_flush_cb);
}

/*--------------------------------------------------------------------*
 *  注册 LCD 的 IO 完成回调                                            *
 *--------------------------------------------------------------------*/
static void init_flush_callback(void)
{
    esp_lcd_panel_io_handle_t io_handle = display_driver_get_panel_io_handle();
    const esp_lcd_panel_io_callbacks_t cbs = {
        .on_color_trans_done = notify_lvgl_flush_ready,
    };
    ESP_ERROR_CHECK(esp_lcd_panel_io_register_event_callbacks(io_handle, &cbs, display));
}

/*--------------------------------------------------------------------*
 *  创建 LVGL 心跳定时器                                                *
 *--------------------------------------------------------------------*/
static void init_tick_timer(void)
{
    const esp_timer_create_args_t tick_timer_args = {
        .callback = &increase_lvgl_tick,
        .name = "lvgl_tick",
    };
    esp_timer_handle_t tick_timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&tick_timer_args, &tick_timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(tick_timer, LVGL_TICK_PERIOD_MS * 1000));
}

/*--------------------------------------------------------------------*
 *  注册触摸输入设备                                                    *
 *--------------------------------------------------------------------*/
static void init_touch_device(void)
{
    esp_lcd_touch_handle_t tp = display_driver_get_touch_handle();
    if (!tp) {
        ESP_LOGW(TAG, "未检测到触摸设备，跳过触摸注册");
        return;
    }

    lv_indev_t *indev = lv_indev_create();
    assert(indev);
    lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
    lv_indev_set_display(indev, display);
    lv_indev_set_user_data(indev, tp);
    lv_indev_set_read_cb(indev, lvgl_touch_cb);
    ESP_LOGI(TAG, "触摸设备已注册");
}

/*--------------------------------------------------------------------*
 *  创建 LVGL 定时器处理任务                                            *
 *--------------------------------------------------------------------*/
static void init_lvgl_task(void)
{
    xTaskCreate(lvgl_port_task, "LVGL", LVGL_TASK_STACK_SIZE, NULL,
                LVGL_TASK_PRIORITY, NULL);
}

/*====================================================================*
 *                         公开 API                                    *
 *====================================================================*/
void lvgl_init(void)
{
    ESP_LOGI(TAG, "初始化 LVGL...");

    init_backlight();
    lv_init();
    init_display_device();
    init_flush_callback();
    init_tick_timer();
    init_touch_device();
    init_lvgl_task();

    gpio_set_level(SPI_BK_LIGHT_PIN, LCD_BK_LIGHT_ON_LEVEL);
    ESP_LOGI(TAG, "LVGL 初始化完成");
}