idf_component_register(
    SRCS "flights.c" "adsb.c" "route.c" "json_http.c"
    INCLUDE_DIRS "include"
    PRIV_REQUIRES
        esp_event esp_http_client esp_timer mbedtls lwjson net settings
)
