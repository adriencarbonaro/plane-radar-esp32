#include "display.h"

#include <driver/spi_master.h>
#include <esp_check.h>
#include <esp_heap_caps.h>
#include <esp_lcd_gc9a01.h>
#include <esp_lcd_panel_io.h>
#include <esp_lcd_panel_ops.h>
#include <esp_log.h>
#include <esp_timer.h>

static const char* TAG = "display";

#define LCD_HOST SPI2_HOST
/** LVGL renders the screen in bands of this many lines, in two buffers: one
 *  is drawn while the other is sent by DMA. */
#define BAND_LINES 30
#define BAND_BYTES (DISPLAY_WIDTH * BAND_LINES * sizeof(uint16_t))

#if CONFIG_PLANE_RADAR_DISPLAY_BGR
#define RGB_ORDER LCD_RGB_ELEMENT_ORDER_BGR
#else
#define RGB_ORDER LCD_RGB_ELEMENT_ORDER_RGB
#endif

static esp_lcd_panel_handle_t s_panel;

/**
 * Panel setup of LovyanGFX 1.2.36 (Panel_GC9A01), used by the C++ version:
 * same registers, gamma and timing. The driver sends SLPOUT, MADCTL and
 * COLMOD before this list.
 */
static const gc9a01_lcd_init_cmd_t s_init_cmds[] = {
    {0xEF, NULL, 0, 0},
    {0xEB, (const uint8_t[]){0x14}, 1, 0},
    {0xFE, NULL, 0, 0},
    {0xEF, NULL, 0, 0},
    {0xEB, (const uint8_t[]){0x14}, 1, 0},
    {0x84, (const uint8_t[]){0x40}, 1, 0},
    {0x85, (const uint8_t[]){0xFF}, 1, 0},
    {0x86, (const uint8_t[]){0xFF}, 1, 0},
    {0x87, (const uint8_t[]){0xFF}, 1, 0},
    {0x8E, (const uint8_t[]){0xFF}, 1, 0},
    {0x8F, (const uint8_t[]){0xFF}, 1, 0},
    {0x88, (const uint8_t[]){0x0A}, 1, 0},
    {0x89, (const uint8_t[]){0x21}, 1, 0},
    {0x8A, (const uint8_t[]){0x00}, 1, 0},
    {0x8B, (const uint8_t[]){0x80}, 1, 0},
    {0x8C, (const uint8_t[]){0x01}, 1, 0},
    {0x8D, (const uint8_t[]){0x01}, 1, 0},
    {0xB6, (const uint8_t[]){0x00, 0x20}, 2, 0},
    {0x90, (const uint8_t[]){0x08, 0x08, 0x08, 0x08}, 4, 0},
    {0xBD, (const uint8_t[]){0x06}, 1, 0},
    {0xBC, (const uint8_t[]){0x00}, 1, 0},
    {0xFF, (const uint8_t[]){0x60, 0x01, 0x04}, 3, 0},
    {0xC3, (const uint8_t[]){0x13}, 1, 0},
    {0xC4, (const uint8_t[]){0x13}, 1, 0},
    {0xC9, (const uint8_t[]){0x22}, 1, 0},
    {0xBE, (const uint8_t[]){0x11}, 1, 0},
    {0xE1, (const uint8_t[]){0x10, 0x0E}, 2, 0},
    {0xDF, (const uint8_t[]){0x21, 0x0C, 0x02}, 3, 0},
    {0xF0, (const uint8_t[]){0x45, 0x09, 0x08, 0x08, 0x26, 0x2A}, 6, 0},
    {0xF1, (const uint8_t[]){0x43, 0x70, 0x72, 0x36, 0x37, 0x6F}, 6, 0},
    {0xF2, (const uint8_t[]){0x45, 0x09, 0x08, 0x08, 0x26, 0x2A}, 6, 0},
    {0xF3, (const uint8_t[]){0x43, 0x70, 0x72, 0x36, 0x37, 0x6F}, 6, 0},
    {0xED, (const uint8_t[]){0x1B, 0x0B}, 2, 0},
    {0xAE, (const uint8_t[]){0x77}, 1, 0},
    {0xCD, (const uint8_t[]){0x63}, 1, 0},
    {0x70,
     (const uint8_t[]){0x07, 0x07, 0x04, 0x0E, 0x0F, 0x09, 0x07, 0x08, 0x03},
     9,
     0},
    {0xE8, (const uint8_t[]){0x34}, 1, 0},
    {0x62,
     (const uint8_t[]){0x18,
                       0x0D,
                       0x71,
                       0xED,
                       0x70,
                       0x70,
                       0x18,
                       0x0F,
                       0x71,
                       0xEF,
                       0x70,
                       0x70},
     12,
     0},
    {0x63,
     (const uint8_t[]){0x18,
                       0x11,
                       0x71,
                       0xF1,
                       0x70,
                       0x70,
                       0x18,
                       0x13,
                       0x71,
                       0xF3,
                       0x70,
                       0x70},
     12,
     0},
    {0x64, (const uint8_t[]){0x28, 0x29, 0xF1, 0x01, 0xF1, 0x00, 0x07}, 7, 0},
    {0x66,
     (const uint8_t
          []){0x3C, 0x00, 0xCD, 0x67, 0x45, 0x45, 0x10, 0x00, 0x00, 0x00},
     10,
     0},
    {0x67,
     (const uint8_t
          []){0x00, 0x3C, 0x00, 0x00, 0x00, 0x01, 0x54, 0x10, 0x32, 0x98},
     10,
     0},
    {0x74, (const uint8_t[]){0x10, 0x68, 0x80, 0x00, 0x00, 0x4E, 0x00}, 7, 0},
    {0x98, (const uint8_t[]){0x3E, 0x07}, 2, 0},
    {0x35, (const uint8_t[]){0x00}, 1, 0},  // tearing effect line on
    {0x11, NULL, 0, 120},                   // sleep out
    {0x29, NULL, 0, 0},                     // display on
};

/** DMA done (ISR): LVGL may reuse the buffer. */
static bool on_color_trans_done(esp_lcd_panel_io_handle_t io,
                                esp_lcd_panel_io_event_data_t* edata,
                                void* user_ctx)
{
    (void)io;
    (void)edata;
    lv_display_flush_ready((lv_display_t*)user_ctx);
    return false;
}

static void flush(lv_display_t* disp, const lv_area_t* area, uint8_t* px)
{
    (void)disp;
    // The panel reads RGB565 most significant byte first.
    lv_draw_rgb565_swap(px, lv_area_get_size(area));
    esp_lcd_panel_draw_bitmap(s_panel,
                              area->x1,
                              area->y1,
                              area->x2 + 1,
                              area->y2 + 1,
                              px);
}

static uint32_t tick_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static esp_err_t init_panel(lv_display_t* disp)
{
    const spi_bus_config_t bus = {
        .sclk_io_num = CONFIG_PLANE_RADAR_DISPLAY_PIN_SCLK,
        .mosi_io_num = CONFIG_PLANE_RADAR_DISPLAY_PIN_MOSI,
        .miso_io_num = -1,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
        .max_transfer_sz = BAND_BYTES,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(LCD_HOST, &bus, SPI_DMA_CH_AUTO),
                        TAG,
                        "spi bus");

    const esp_lcd_panel_io_spi_config_t io_cfg = {
        .cs_gpio_num = CONFIG_PLANE_RADAR_DISPLAY_PIN_CS,
        .dc_gpio_num = CONFIG_PLANE_RADAR_DISPLAY_PIN_DC,
        .spi_mode = 0,
        .pclk_hz = CONFIG_PLANE_RADAR_DISPLAY_SPI_MHZ * 1000 * 1000,
        .trans_queue_depth = 10,
        .on_color_trans_done = on_color_trans_done,
        .user_ctx = disp,
        .lcd_cmd_bits = 8,
        .lcd_param_bits = 8,
    };
    esp_lcd_panel_io_handle_t io = NULL;
    ESP_RETURN_ON_ERROR(
        esp_lcd_new_panel_io_spi((esp_lcd_spi_bus_handle_t)LCD_HOST,
                                 &io_cfg,
                                 &io),
        TAG,
        "panel io");

    const gc9a01_vendor_config_t vendor = {
        .init_cmds = s_init_cmds,
        .init_cmds_size = sizeof(s_init_cmds) / sizeof(s_init_cmds[0]),
    };
    const esp_lcd_panel_dev_config_t panel_cfg = {
        .reset_gpio_num = CONFIG_PLANE_RADAR_DISPLAY_PIN_RST,
        .rgb_ele_order = RGB_ORDER,
        .bits_per_pixel = 16,
        .vendor_config = (void*)&vendor,
    };
    ESP_RETURN_ON_ERROR(esp_lcd_new_panel_gc9a01(io, &panel_cfg, &s_panel),
                        TAG,
                        "panel");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_reset(s_panel), TAG, "reset");
    ESP_RETURN_ON_ERROR(esp_lcd_panel_init(s_panel), TAG, "init");
    ESP_RETURN_ON_ERROR(
        esp_lcd_panel_invert_color(s_panel, CONFIG_PLANE_RADAR_DISPLAY_INVERT),
        TAG,
        "invert");
    return esp_lcd_panel_disp_on_off(s_panel, true);
}

esp_err_t display_init(lv_display_t** out)
{
    lv_init();
    lv_tick_set_cb(tick_ms);
    lv_display_t* disp = lv_display_create(DISPLAY_WIDTH, DISPLAY_HEIGHT);
    ESP_RETURN_ON_FALSE(disp, ESP_ERR_NO_MEM, TAG, "no display");
    ESP_RETURN_ON_ERROR(init_panel(disp), TAG, "panel setup failed");

    void* buf1 = heap_caps_malloc(BAND_BYTES, MALLOC_CAP_DMA);
    void* buf2 = heap_caps_malloc(BAND_BYTES, MALLOC_CAP_DMA);
    ESP_RETURN_ON_FALSE(buf1 && buf2, ESP_ERR_NO_MEM, TAG, "no draw buffers");
    lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
    lv_display_set_buffers(disp,
                           buf1,
                           buf2,
                           BAND_BYTES,
                           LV_DISPLAY_RENDER_MODE_PARTIAL);
    lv_display_set_flush_cb(disp, flush);
    *out = disp;
    return ESP_OK;
}
