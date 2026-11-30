file(GLOB FONT_SRCS "${CMAKE_CURRENT_LIST_DIR}/fonts/*.c")

idf_component_register(
    SRCS
        "ui.c"
        "view.c"
        "fonts.c"
        "geo.c"
        "radar_view.c"
        "plane_view.c"
        "status_screens.c"
        "data/large_airports.c"
        ${FONT_SRCS}
    INCLUDE_DIRS "include"
    PRIV_INCLUDE_DIRS "."
    PRIV_REQUIRES
        display esp_event esp_timer flights lvgl__lvgl net portal settings
)
