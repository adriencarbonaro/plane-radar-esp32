idf_component_register(
    SRCS "main.c"
    PRIV_REQUIRES
        nvs_flash esp_event esp_timer button flights net portal settings ui
)

# Resolve version.h, generated into the build dir by the Makefile `version`
# target (scripts/build_version.py).
target_include_directories(${COMPONENT_LIB} PRIVATE
    "${CMAKE_BINARY_DIR}/"
)
