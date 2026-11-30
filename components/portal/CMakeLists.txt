idf_component_register(
    SRCS "portal.c" "captive_dns.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_event
    PRIV_REQUIRES esp_http_server esp_wifi lwip settings
)
