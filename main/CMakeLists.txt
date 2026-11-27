idf_component_register(
    SRCS
        "main.cpp"
        "data/large_airports_data.cpp"
        "hardware/display.cpp"
        "hardware/display_font.cpp"
        "services/adsb_client.cpp"
        "services/boot_button.cpp"
        "services/dns_server.cpp"
        "services/radar_location.cpp"
        "services/route_client.cpp"
        "services/settings_store.cpp"
        "services/web_portal.cpp"
        "services/wifi_setup.cpp"
        "ui/plane_view.cpp"
        "ui/radar_display.cpp"
        "ui/radar_range.cpp"
        "ui/runway_overlay.cpp"
        "ui/status_screens.cpp"
    INCLUDE_DIRS "include"
    EMBED_FILES "data/ui_font.vlw"
    PRIV_REQUIRES
        nvs_flash esp_wifi esp_netif esp_event esp_http_client
        esp_http_server esp_timer esp_driver_gpio mbedtls lwip
)

# Resolve version.h, generated into the build dir by the Makefile `version`
# target (scripts/build_version.py).
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${CMAKE_BINARY_DIR}/"
)
