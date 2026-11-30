#include <esp_log.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flights_internal.h"

static const char* TAG = "adsb";

#define API_BASE "https://opendata.adsb.fi/api/v3/lat/"
#define TIMEOUT_MS 6000
#define KM_PER_NM 1.852f
/** Aircraft reporting alt_baro "ground" are hidden. */
#define SHOW_GROUND_AIRCRAFT false
/** A very stale fix is not flung far by dead-reckoning. */
#define MAX_POS_AGE_S 30.0f

/** Numeric fields read from each aircraft; others never reach RAM. */
typedef enum
{
    F_LAT,
    F_LON,
    F_TRUE_HEADING,
    F_MAG_HEADING,
    F_TRACK,
    F_DIR,
    F_GS,
    F_TAS,
    F_IAS,
    F_ALT_BARO,
    F_ALT_GEOM,
    F_SEEN_POS,
    F_COUNT,
} field_t;

static const char* const FIELD_KEYS[F_COUNT] = {
    [F_LAT] = "lat",
    [F_LON] = "lon",
    [F_TRUE_HEADING] = "true_heading",
    [F_MAG_HEADING] = "mag_heading",
    [F_TRACK] = "track",
    [F_DIR] = "dir",
    [F_GS] = "gs",
    [F_TAS] = "tas",
    [F_IAS] = "ias",
    [F_ALT_BARO] = "alt_baro",
    [F_ALT_GEOM] = "alt_geom",
    [F_SEEN_POS] = "seen_pos",
};

/** One aircraft object while it is being parsed. */
typedef struct
{
    float value[F_COUNT];
    uint32_t present;  // bit per field_t
    bool on_ground;    // alt_baro: "ground"
    char flight[9];
    char hex[9];
    char type[5];
} raw_aircraft_t;

typedef struct
{
    aircraft_t* out;
    size_t max_out;
    size_t count;
    bool in_aircraft;
    raw_aircraft_t cur;
} parse_ctx_t;

static bool has(const raw_aircraft_t* r, field_t f)
{
    return (r->present & (1u << f)) != 0;
}

/** First field present in `order`, or 0. */
static float pick(const raw_aircraft_t* r, const field_t* order, size_t n)
{
    for (size_t i = 0; i < n; ++i)
    {
        if (has(r, order[i]))
        {
            return r->value[order[i]];
        }
    }
    return 0.0f;
}

static void finish_aircraft(parse_ctx_t* ctx)
{
    const raw_aircraft_t* r = &ctx->cur;
    if (!has(r, F_LAT) || !has(r, F_LON) || ctx->count >= ctx->max_out ||
        (r->on_ground && !SHOW_GROUND_AIRCRAFT))
    {
        return;
    }
    static const field_t nose[] = {F_TRUE_HEADING,
                                   F_MAG_HEADING,
                                   F_TRACK,
                                   F_DIR};
    static const field_t track[] = {F_TRACK,
                                    F_TRUE_HEADING,
                                    F_MAG_HEADING,
                                    F_DIR};
    static const field_t speed[] = {F_GS, F_TAS, F_IAS};

    aircraft_t* a = &ctx->out[ctx->count++];
    memset(a, 0, sizeof(*a));
    a->lat = r->value[F_LAT];
    a->lon = r->value[F_LON];
    a->nose_deg = pick(r, nose, 4);
    a->track_deg = pick(r, track, 4);
    a->gs_knots = pick(r, speed, 3);
    // seen_pos: seconds since the position was measured.
    float seen = has(r, F_SEEN_POS) ? r->value[F_SEEN_POS] : 0.0f;
    seen = seen < 0.0f ? 0.0f : (seen > MAX_POS_AGE_S ? MAX_POS_AGE_S : seen);
    a->pos_age_ms = (uint32_t)(seen * 1000.0f);

    strlcpy(a->callsign,
            r->flight[0] != '\0' ? r->flight : r->hex,
            sizeof(a->callsign));
    strlcpy(a->type, r->type, sizeof(a->type));
    if (r->on_ground)
    {
        strlcpy(a->alt, "GND", sizeof(a->alt));
    }
    else if (has(r, F_ALT_BARO) || has(r, F_ALT_GEOM))
    {
        const float alt =
            has(r, F_ALT_BARO) ? r->value[F_ALT_BARO] : r->value[F_ALT_GEOM];
        snprintf(a->alt, sizeof(a->alt), "%ld ft", lroundf(alt));
    }
}

static void on_field(parse_ctx_t* ctx,
                     const lwjson_stream_parser_t* jsp,
                     const char* key,
                     lwjson_stream_type_t type)
{
    raw_aircraft_t* r = &ctx->cur;
    if (type == LWJSON_STREAM_TYPE_NUMBER)
    {
        for (int f = 0; f < F_COUNT; ++f)
        {
            if (strcmp(key, FIELD_KEYS[f]) == 0)
            {
                r->value[f] = strtof(jsp->data.prim.buff, NULL);
                r->present |= 1u << f;
                return;
            }
        }
        return;
    }
    if (type != LWJSON_STREAM_TYPE_STRING)
    {
        return;
    }
    const char* value = json_string(jsp);
    if (value == NULL)
    {
        return;
    }
    if (strcmp(key, "alt_baro") == 0)
    {
        r->on_ground = strcmp(value, "ground") == 0;
    }
    else if (strcmp(key, "flight") == 0)
    {
        json_text_ascii(value, r->flight, sizeof(r->flight));
    }
    else if (strcmp(key, "hex") == 0)
    {
        json_text_ascii(value, r->hex, sizeof(r->hex));
    }
    else if (strcmp(key, "t") == 0)
    {
        json_text_ascii(value, r->type, sizeof(r->type));
    }
}

/**
 * Response: {"ac": [ {aircraft}, ... ], ...}. Stack inside an aircraft:
 * [0] object, [1] key "ac", [2] array, [3] object, [4] key of the field.
 */
static void on_json(lwjson_stream_parser_t* jsp, lwjson_stream_type_t type)
{
    parse_ctx_t* ctx = lwjson_stream_get_user_data(jsp);
    const char* list = json_key_at(jsp, 1);
    if (list == NULL || strcmp(list, "ac") != 0 || jsp->stack_pos < 3 ||
        jsp->stack[2].type != LWJSON_STREAM_TYPE_ARRAY)
    {
        return;
    }
    if (jsp->stack_pos == 3)
    {
        // Aircraft start (before its push) or end (after its pop).
        if (type == LWJSON_STREAM_TYPE_OBJECT)
        {
            memset(&ctx->cur, 0, sizeof(ctx->cur));
            ctx->in_aircraft = true;
        }
        else if (type == LWJSON_STREAM_TYPE_OBJECT_END && ctx->in_aircraft)
        {
            ctx->in_aircraft = false;
            finish_aircraft(ctx);
        }
        return;
    }
    const char* key = json_key_at(jsp, 4);
    if (jsp->stack_pos == 5 && ctx->in_aircraft && key != NULL &&
        jsp->stack[3].type == LWJSON_STREAM_TYPE_OBJECT)
    {
        on_field(ctx, jsp, key, type);
    }
}

#if CONFIG_PLANE_RADAR_DEBUG
/** One line per aircraft: callsign, type, altitude, speed, track, distance. */
static void log_aircraft(const aircraft_t* planes,
                         size_t n,
                         double center_lat,
                         double center_lon)
{
    static const char* const dirs[] =
        {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    const float deg = (float)M_PI / 180.0f;
    const float cos_lat = cosf((float)center_lat * deg);
    for (size_t i = 0; i < n; ++i)
    {
        const aircraft_t* a = &planes[i];
        const float dx_km = (a->lon - (float)center_lon) * 111.32f * cos_lat;
        const float dy_km = (a->lat - (float)center_lat) * 110.57f;
        float bearing = atan2f(dx_km, dy_km) / deg;
        if (bearing < 0.0f)
        {
            bearing += 360.0f;
        }
        ESP_LOGI(TAG,
                 "  %-8s %-4s %-10s %4.0f km/h  trk %3.0f  %5.1f km %-2s  "
                 "(%.4f, %.4f)",
                 a->callsign[0] != '\0' ? a->callsign : "?",
                 a->type[0] != '\0' ? a->type : "?",
                 a->alt[0] != '\0' ? a->alt : "?",
                 (double)(a->gs_knots * KM_PER_NM),
                 (double)a->track_deg,
                 (double)sqrtf(dx_km * dx_km + dy_km * dy_km),
                 dirs[(int)((bearing + 22.5f) / 45.0f) % 8],
                 (double)a->lat,
                 (double)a->lon);
    }
}
#endif

bool adsb_fetch(double lat,
                double lon,
                float radius_km,
                aircraft_t* out,
                size_t max_out,
                size_t* count)
{
    char url[160];
    snprintf(url,
             sizeof(url),
             API_BASE "%.6f/lon/%.6f/dist/%.1f",
             lat,
             lon,
             (double)(radius_km / KM_PER_NM));

    static lwjson_stream_parser_t parser;  // only the fetch task parses
    static parse_ctx_t ctx;
    ctx = (parse_ctx_t){.out = out, .max_out = max_out};
    lwjson_stream_init(&parser, on_json);
    lwjson_stream_set_user_data(&parser, &ctx);

    int status = 0;
    const esp_err_t err = http_get_json(url, TIMEOUT_MS, &parser, &status);
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG,
                 "request failed: %s, HTTP %d",
                 esp_err_to_name(err),
                 status);
        return false;
    }
    *count = ctx.count;
    ESP_LOGI(TAG, "%u aircraft", (unsigned)ctx.count);
#if CONFIG_PLANE_RADAR_DEBUG
    log_aircraft(out, ctx.count, lat, lon);
#endif
    return true;
}
