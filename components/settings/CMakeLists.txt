idf_component_register(
    SRCS "settings.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_event
    PRIV_REQUIRES nvs_flash
)
