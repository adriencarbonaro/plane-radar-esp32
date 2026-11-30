#pragma once

/**
 * GC9A01 round 240x240 display on SPI (esp_lcd), driven by LVGL. LVGL is not
 * thread-safe: display_init() and every LVGL call must come from one task.
 */

#include <esp_err.h>
#include <lvgl.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DISPLAY_WIDTH 240
#define DISPLAY_HEIGHT 240

/**
 * Initializes the SPI bus, the panel and LVGL (lv_init, tick, display with
 * two DMA band buffers). Call once, from the task that runs LVGL.
 */
esp_err_t display_init(lv_display_t** out);

#ifdef __cplusplus
}
#endif
