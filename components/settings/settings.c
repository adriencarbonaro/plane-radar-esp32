#include "settings.h"

#include <esp_check.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <nvs.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

ESP_EVENT_DEFINE_BASE(SETTINGS_EVENT);

static const char* TAG = "settings";

// Same namespaces and keys as the C++ version, so saved settings are kept.
#define NS_LOCATION "radar"
#define KEY_LAT "lat"  // double, stored as a blob
#define KEY_LON "lon"
#define NS_DISPLAY "planeradar"
#define KEY_RANGE "rangeIdx"  // u8
#define KEY_MILES "useMiles"  // u8, 0 or 1
#define KEY_RUNWAYS "showRwys"
#define KEY_VIEW "planeView"  // u8, 1 = nearest aircraft

#define DEFAULT_RANGE_INDEX 3  // 25 km ring
#define KM_PER_MILE 1.609344f

/**
 * Ring 3 distances (km). For ADS-B on a 1.28" display:
 *   5 km: pattern / very local (airfield vicinity)
 *  10 km: neighborhood spotting
 *  15 km: wider local area
 *  25 km: metro / regional picture (default)
 */
static const float s_range_ring3_km[] = {5.0f, 10.0f, 15.0f, 25.0f};
_Static_assert(sizeof(s_range_ring3_km) / sizeof(s_range_ring3_km[0]) ==
                   SETTINGS_RANGE_COUNT,
               "one distance per range preset");
#define DEFAULT_USE_MILES false
#define DEFAULT_SHOW_RUNWAYS true

#define DISPLAY_FIELDS                                                      \
    (SETTINGS_FIELD_RANGE | SETTINGS_FIELD_MILES | SETTINGS_FIELD_RUNWAYS | \
     SETTINGS_FIELD_VIEW)

/** Guards s_settings; held only to copy it, never across NVS calls. */
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
/** Serializes writers so NVS and the events follow the order of the changes. */
static SemaphoreHandle_t s_write_mutex;
static settings_t s_settings;
static double s_default_lat;
static double s_default_lon;

/** false for NaN too (missing value). */
static bool valid_location(double lat, double lon)
{
    return lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
}

static void parse_default_location(void)
{
    char* lat_end = NULL;
    char* lon_end = NULL;
    s_default_lat = strtod(CONFIG_PLANE_RADAR_DEFAULT_LAT, &lat_end);
    s_default_lon = strtod(CONFIG_PLANE_RADAR_DEFAULT_LON, &lon_end);
    if (*lat_end != '\0' || *lon_end != '\0' ||
        !valid_location(s_default_lat, s_default_lon))
    {
        ESP_LOGE(TAG, "invalid default location in menuconfig, using 0, 0");
        s_default_lat = 0.0;
        s_default_lon = 0.0;
    }
}

/** NaN when missing. */
static double load_double(nvs_handle_t handle, const char* key)
{
    double value = NAN;
    size_t len = sizeof(value);
    if (nvs_get_blob(handle, key, &value, &len) != ESP_OK ||
        len != sizeof(value))
    {
        return NAN;
    }
    return value;
}

/** Leaves *value unchanged when the key is missing. */
static void load_bool(nvs_handle_t handle, const char* key, bool* value)
{
    uint8_t raw = 0;
    if (nvs_get_u8(handle, key, &raw) == ESP_OK)
    {
        *value = raw != 0;
    }
}

/** false when the namespace was never written (not an error). */
static bool open_read_only(const char* ns, nvs_handle_t* handle)
{
    const esp_err_t err = nvs_open(ns, NVS_READONLY, handle);
    if (err != ESP_OK && err != ESP_ERR_NVS_NOT_FOUND)
    {
        ESP_LOGW(TAG, "open %s: %s", ns, esp_err_to_name(err));
    }
    return err == ESP_OK;
}

static void load(settings_t* s)
{
    nvs_handle_t handle;
    if (open_read_only(NS_LOCATION, &handle))
    {
        const double lat = load_double(handle, KEY_LAT);
        const double lon = load_double(handle, KEY_LON);
        nvs_close(handle);
        if (valid_location(lat, lon))
        {
            s->lat = lat;
            s->lon = lon;
        }
    }

    if (open_read_only(NS_DISPLAY, &handle))
    {
        uint8_t range = s->range_index;
        bool plane_view = s->view == SETTINGS_VIEW_PLANE;
        nvs_get_u8(handle, KEY_RANGE, &range);
        load_bool(handle, KEY_MILES, &s->use_miles);
        load_bool(handle, KEY_RUNWAYS, &s->show_runways);
        load_bool(handle, KEY_VIEW, &plane_view);
        nvs_close(handle);
        if (range < SETTINGS_RANGE_COUNT)
        {
            s->range_index = range;
        }
        s->view = plane_view ? SETTINGS_VIEW_PLANE : SETTINGS_VIEW_RADAR;
    }
}

/** Writes the `fields` of `s` to NVS. */
static esp_err_t save(const settings_t* s, uint32_t fields)
{
    nvs_handle_t handle;
    esp_err_t err = ESP_OK;

    if (fields & SETTINGS_FIELD_LOCATION)
    {
        ESP_RETURN_ON_ERROR(nvs_open(NS_LOCATION, NVS_READWRITE, &handle),
                            TAG,
                            "open " NS_LOCATION);
        err = nvs_set_blob(handle, KEY_LAT, &s->lat, sizeof(s->lat));
        if (err == ESP_OK)
        {
            err = nvs_set_blob(handle, KEY_LON, &s->lon, sizeof(s->lon));
        }
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
        ESP_RETURN_ON_ERROR(err, TAG, "save location");
    }

    if (fields & DISPLAY_FIELDS)
    {
        ESP_RETURN_ON_ERROR(nvs_open(NS_DISPLAY, NVS_READWRITE, &handle),
                            TAG,
                            "open " NS_DISPLAY);
        if (fields & SETTINGS_FIELD_RANGE)
        {
            err = nvs_set_u8(handle, KEY_RANGE, s->range_index);
        }
        if (err == ESP_OK && (fields & SETTINGS_FIELD_MILES))
        {
            err = nvs_set_u8(handle, KEY_MILES, s->use_miles);
        }
        if (err == ESP_OK && (fields & SETTINGS_FIELD_RUNWAYS))
        {
            err = nvs_set_u8(handle, KEY_RUNWAYS, s->show_runways);
        }
        if (err == ESP_OK && (fields & SETTINGS_FIELD_VIEW))
        {
            err = nvs_set_u8(handle, KEY_VIEW, s->view == SETTINGS_VIEW_PLANE);
        }
        if (err == ESP_OK)
        {
            err = nvs_commit(handle);
        }
        nvs_close(handle);
        ESP_RETURN_ON_ERROR(err, TAG, "save display settings");
    }
    return ESP_OK;
}

static void log_settings(const char* what, const settings_t* s)
{
    ESP_LOGI(TAG,
             "%s: location %.6f, %.6f | range %u | %s | runways %s | %s view",
             what,
             s->lat,
             s->lon,
             s->range_index,
             s->use_miles ? "miles" : "km",
             s->show_runways ? "on" : "off",
             s->view == SETTINGS_VIEW_PLANE ? "plane" : "radar");
}

static void announce(uint32_t changed)
{
    const esp_err_t err = esp_event_post(SETTINGS_EVENT,
                                         SETTINGS_EVENT_CHANGED,
                                         &changed,
                                         sizeof(changed),
                                         pdMS_TO_TICKS(100));
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "change event not posted: %s", esp_err_to_name(err));
    }
}

/**
 * Copies the `fields` of `in` into the current settings. Returns the mask of
 * the fields that changed and the resulting settings in *out.
 */
static uint32_t update(const settings_t* in, uint32_t fields, settings_t* out)
{
    uint32_t changed = 0;
    taskENTER_CRITICAL(&s_lock);
    settings_t* s = &s_settings;
    if ((fields & SETTINGS_FIELD_LOCATION) &&
        (in->lat != s->lat || in->lon != s->lon))
    {
        s->lat = in->lat;
        s->lon = in->lon;
        changed |= SETTINGS_FIELD_LOCATION;
    }
    if ((fields & SETTINGS_FIELD_RANGE) && in->range_index != s->range_index)
    {
        s->range_index = in->range_index;
        changed |= SETTINGS_FIELD_RANGE;
    }
    if ((fields & SETTINGS_FIELD_MILES) && in->use_miles != s->use_miles)
    {
        s->use_miles = in->use_miles;
        changed |= SETTINGS_FIELD_MILES;
    }
    if ((fields & SETTINGS_FIELD_RUNWAYS) &&
        in->show_runways != s->show_runways)
    {
        s->show_runways = in->show_runways;
        changed |= SETTINGS_FIELD_RUNWAYS;
    }
    if ((fields & SETTINGS_FIELD_VIEW) && in->view != s->view)
    {
        s->view = in->view;
        changed |= SETTINGS_FIELD_VIEW;
    }
    *out = *s;
    taskEXIT_CRITICAL(&s_lock);
    return changed;
}

esp_err_t settings_init(void)
{
    if (s_write_mutex == NULL)
    {
        s_write_mutex = xSemaphoreCreateMutex();
        ESP_RETURN_ON_FALSE(s_write_mutex, ESP_ERR_NO_MEM, TAG, "no mutex");
    }
    parse_default_location();

    settings_t s = {
        .lat = s_default_lat,
        .lon = s_default_lon,
        .range_index = DEFAULT_RANGE_INDEX,
        .use_miles = DEFAULT_USE_MILES,
        .show_runways = DEFAULT_SHOW_RUNWAYS,
        .view = SETTINGS_VIEW_RADAR,
    };
    load(&s);

    taskENTER_CRITICAL(&s_lock);
    s_settings = s;
    taskEXIT_CRITICAL(&s_lock);
    log_settings("loaded", &s);
    return ESP_OK;
}

void settings_get(settings_t* out)
{
    taskENTER_CRITICAL(&s_lock);
    *out = s_settings;
    taskEXIT_CRITICAL(&s_lock);
}

esp_err_t settings_set(const settings_t* in, uint32_t fields)
{
    esp_err_t result = ESP_OK;
    if ((fields & SETTINGS_FIELD_LOCATION) && !valid_location(in->lat, in->lon))
    {
        ESP_LOGW(TAG, "invalid location %f, %f ignored", in->lat, in->lon);
        fields &= ~SETTINGS_FIELD_LOCATION;
        result = ESP_ERR_INVALID_ARG;
    }
    if ((fields & SETTINGS_FIELD_RANGE) &&
        in->range_index >= SETTINGS_RANGE_COUNT)
    {
        ESP_LOGW(TAG, "invalid range %u ignored", in->range_index);
        fields &= ~SETTINGS_FIELD_RANGE;
        result = ESP_ERR_INVALID_ARG;
    }
    if ((fields & SETTINGS_FIELD_VIEW) && in->view != SETTINGS_VIEW_RADAR &&
        in->view != SETTINGS_VIEW_PLANE)
    {
        ESP_LOGW(TAG, "invalid view %d ignored", (int)in->view);
        fields &= ~SETTINGS_FIELD_VIEW;
        result = ESP_ERR_INVALID_ARG;
    }

    xSemaphoreTake(s_write_mutex, portMAX_DELAY);
    settings_t current;
    const uint32_t changed = update(in, fields, &current);
    if (changed != 0)
    {
        // Saving failure keeps the change for this session: still announce it.
        const esp_err_t err = save(&current, changed);
        if (result == ESP_OK)
        {
            result = err;
        }
        log_settings("changed", &current);
        announce(changed);
    }
    xSemaphoreGive(s_write_mutex);
    return result;
}

/** Missing keys are not an error. */
static esp_err_t erase_keys(const char* ns, const char* const* keys, size_t n)
{
    nvs_handle_t handle;
    ESP_RETURN_ON_ERROR(nvs_open(ns, NVS_READWRITE, &handle),
                        TAG,
                        "open %s",
                        ns);
    esp_err_t err = ESP_OK;
    for (size_t i = 0; i < n && err == ESP_OK; ++i)
    {
        err = nvs_erase_key(handle, keys[i]);
        if (err == ESP_ERR_NVS_NOT_FOUND)
        {
            err = ESP_OK;
        }
    }
    if (err == ESP_OK)
    {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

esp_err_t settings_reset(void)
{
    static const char* const location_keys[] = {KEY_LAT, KEY_LON};
    static const char* const display_keys[] = {KEY_MILES, KEY_RUNWAYS};
    const settings_t defaults = {
        .lat = s_default_lat,
        .lon = s_default_lon,
        .use_miles = DEFAULT_USE_MILES,
        .show_runways = DEFAULT_SHOW_RUNWAYS,
    };

    xSemaphoreTake(s_write_mutex, portMAX_DELAY);
    // Erased rather than overwritten: a firmware with other defaults applies
    // them.
    esp_err_t err = erase_keys(NS_LOCATION, location_keys, 2);
    if (err == ESP_OK)
    {
        err = erase_keys(NS_DISPLAY, display_keys, 2);
    }
    settings_t current;
    const uint32_t changed = update(
        &defaults,
        SETTINGS_FIELD_LOCATION | SETTINGS_FIELD_MILES | SETTINGS_FIELD_RUNWAYS,
        &current);
    if (changed != 0)
    {
        log_settings("reset", &current);
        announce(changed);
    }
    xSemaphoreGive(s_write_mutex);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "reset: %s", esp_err_to_name(err));
    }
    return err;
}

float settings_range_ring3_km(uint8_t index)
{
    return s_range_ring3_km[index < SETTINGS_RANGE_COUNT ? index
                                                         : DEFAULT_RANGE_INDEX];
}

void settings_range_label(uint8_t index, bool miles, char* buf, size_t len)
{
    const float km = settings_range_ring3_km(index);
    if (miles)
    {
        snprintf(buf, len, "%dmi", (int)lroundf(km / KM_PER_MILE));
    }
    else
    {
        snprintf(buf, len, "%dkm", (int)lroundf(km));
    }
}
