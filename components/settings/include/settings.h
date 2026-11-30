#pragma once

/**
 * User settings (radar location, range, units, overlay, view), persisted in
 * NVS. Thread-safe: any task may read or write them. Every change is announced
 * with SETTINGS_EVENT_CHANGED on the default event loop.
 */

#include <esp_err.h>
#include <esp_event.h>

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(SETTINGS_EVENT);

typedef enum
{
    /** Event data: uint32_t, mask of the settings_field_t that changed. */
    SETTINGS_EVENT_CHANGED,
} settings_event_id_t;

typedef enum
{
    SETTINGS_FIELD_LOCATION = 1 << 0,
    SETTINGS_FIELD_RANGE = 1 << 1,
    SETTINGS_FIELD_MILES = 1 << 2,
    SETTINGS_FIELD_RUNWAYS = 1 << 3,
    SETTINGS_FIELD_VIEW = 1 << 4,
} settings_field_t;

typedef enum
{
    SETTINGS_VIEW_RADAR,
    SETTINGS_VIEW_PLANE,  // nearest aircraft
} settings_view_t;

/** Number of radar range presets; range_index is below this. */
#define SETTINGS_RANGE_COUNT 4

typedef struct
{
    double lat;
    double lon;
    uint8_t range_index;
    bool use_miles;
    bool show_runways;
    settings_view_t view;
} settings_t;

/**
 * Loads the settings from NVS (defaults for anything missing). Call once,
 * after nvs_flash_init() and esp_event_loop_create_default().
 */
esp_err_t settings_init(void);

/** Copies the current settings. */
void settings_get(settings_t* out);

/**
 * Applies the `fields` (settings_field_t mask) of `in`; other fields are
 * ignored. Invalid fields are skipped and ESP_ERR_INVALID_ARG is returned,
 * the valid ones are still applied. Changed fields are saved and announced.
 */
esp_err_t settings_set(const settings_t* in, uint32_t fields);

/** Location, units and runway overlay back to their defaults (Wi-Fi reset).
 */
esp_err_t settings_reset(void);

/**
 * Distance labelled on ring 3 of the radar (3/4 of the outer ring), in km, for
 * a range preset. An invalid index gives the default preset.
 */
float settings_range_ring3_km(uint8_t index);

/** Label of a range preset, e.g. "10km" or "6mi". */
void settings_range_label(uint8_t index, bool miles, char* buf, size_t len);

#ifdef __cplusplus
}
#endif
