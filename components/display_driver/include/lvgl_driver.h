#pragma once

#include "lvgl.h"
#include "display_driver.h"

#define LVGL_DRAW_BUF_LINES    40
#define LVGL_TICK_PERIOD_MS    2
#define LVGL_TASK_STACK_SIZE   (8 * 1024)
#define LVGL_TASK_PRIORITY     2

void lvgl_port_lock(void);
void lvgl_port_unlock(void);

void lvgl_init(void);