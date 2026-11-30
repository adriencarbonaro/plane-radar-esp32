idf_component_register(
    SRCS "display.c"
    INCLUDE_DIRS "include"
    REQUIRES lvgl__lvgl
    PRIV_REQUIRES esp_lcd esp_driver_spi esp_timer espressif__esp_lcd_gc9a01
)
