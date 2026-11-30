#include <esp_timer.h>

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ui_internal.h"

#define KM_PER_MILE 1.609344f
/** Another aircraft replaces the shown one only if closer by at least this. */
#define SWITCH_MARGIN_KM 1.0f
/** Positions older than this are too stale to show. */
#define STALE_US (30LL * 1000 * 1000)
/** The C++ version scaled a 15 px font: sizes below are in that unit. */
#define BASE_FONT_PX 15.0f
#define MAX_LINES 8

typedef struct
{
    char text[48];
    int16_t y;  // center
    int16_t max_w;
    float scale;  // of BASE_FONT_PX
    lv_color_t color;
} fitted_line_t;

typedef struct
{
    bool has_arrow;
    lv_point_t arrow[3];
    fitted_line_t lines[MAX_LINES];
    size_t line_count;
} plane_model_t;

static plane_model_t s_model;
/** Callsign shown, so the view does not jump between aircraft. */
static char s_selected[9];

typedef struct
{
    aircraft_t plane;
    float dx_km;
    float dy_km;
    float dist_km;
} target_t;

/**
 * Nearest aircraft, with hysteresis: switch only when another one is clearly
 * closer, or when the shown one is gone.
 */
static bool select_target(const settings_t* s, target_t* out)
{
    static aircraft_t planes[FLIGHTS_MAX_AIRCRAFT];
    int64_t fetched_us = 0;
    const size_t n =
        flights_snapshot(planes, FLIGHTS_MAX_AIRCRAFT, &fetched_us);
    const int64_t now_us = esp_timer_get_time();
    if (fetched_us == 0 || now_us - fetched_us > STALE_US)
    {
        return false;
    }
    const float max_km = geo_fetch_radius_km(s);
    target_t best = {0};
    target_t current = {0};
    bool has_best = false;
    bool has_current = false;
    for (size_t i = 0; i < n; ++i)
    {
        target_t t = {.plane = planes[i]};
        float lat = 0.0f;
        float lon = 0.0f;
        geo_extrapolate(&planes[i], fetched_us, now_us, &lat, &lon);
        geo_offset_km(s, lat, lon, &t.dx_km, &t.dy_km, &t.dist_km);
        if (t.dist_km > max_km)
        {
            continue;
        }
        if (!has_best || t.dist_km < best.dist_km)
        {
            best = t;
            has_best = true;
        }
        if (strcmp(t.plane.callsign, s_selected) == 0)
        {
            current = t;
            has_current = true;
        }
    }
    if (!has_best)
    {
        s_selected[0] = '\0';
        return false;
    }
    const bool keep =
        has_current && best.dist_km > current.dist_km - SWITCH_MARGIN_KM;
    *out = keep ? current : best;
    strlcpy(s_selected, out->plane.callsign, sizeof(s_selected));
    return true;
}

/** Home airports (menuconfig): for arrivals, the origin city is shown. */
static bool is_home_airport(const char* code)
{
    const size_t len = strlen(code);
    if (len == 0)
    {
        return false;
    }
    const char* list = CONFIG_PLANE_RADAR_HOME_AIRPORTS;
    for (const char* p = strstr(list, code); p != NULL; p = strstr(p + 1, code))
    {
        const bool starts = p == list || p[-1] == ' ' || p[-1] == ',';
        const bool ends = p[len] == '\0' || p[len] == ' ' || p[len] == ',';
        if (starts && ends)
        {
            return true;
        }
    }
    return false;
}

static void add_line(const char* text,
                     int y,
                     int max_w,
                     float scale,
                     lv_color_t color)
{
    if (text[0] == '\0' || s_model.line_count >= MAX_LINES)
    {
        return;
    }
    fitted_line_t* line = &s_model.lines[s_model.line_count++];
    strlcpy(line->text, text, sizeof(line->text));
    line->y = (int16_t)y;
    line->max_w = (int16_t)max_w;
    line->scale = scale;
    line->color = color;
}

/** Arrow on the rim pointing at the aircraft (north up). */
static void set_arrow(float dx_km, float dy_km)
{
    const float a = atan2f(dx_km, dy_km);
    const float sx = sinf(a);
    const float cy = -cosf(a);
    const struct
    {
        float r;
        float side;
    } pts[3] = {{118, 0}, {105, 7}, {105, -7}};
    for (int i = 0; i < 3; ++i)
    {
        s_model.arrow[i].x =
            CENTER_X + (int)lroundf(sx * pts[i].r - cy * pts[i].side);
        s_model.arrow[i].y =
            CENTER_Y + (int)lroundf(cy * pts[i].r + sx * pts[i].side);
    }
    s_model.has_arrow = true;
}

static void add_route(const route_t* route)
{
    const lv_color_t grey = lv_color_make(150, 150, 150);
    if (route->status != ROUTE_FOUND)
    {
        add_line(
            route->status == ROUTE_PENDING ? "Looking up..." : "Route unknown",
            112,
            190,
            0.95f,
            grey);
        return;
    }
    // Arriving at a home airport: the interesting city is the origin.
    const bool arriving = is_home_airport(route->destination.code) &&
                          !is_home_airport(route->origin.code);
    const route_airport_t* other =
        arriving ? &route->origin : &route->destination;
    add_line(arriving ? "from" : "to", 84, 150, 0.9f, grey);
    add_line(other->city[0] != '\0' ? other->city : other->code,
             111,
             196,
             1.6f,
             lv_color_make(255, 200, 0));
    char codes[16];
    snprintf(codes,
             sizeof(codes),
             "%s > %s",
             route->origin.code,
             route->destination.code);
    add_line(codes, 140, 170, 1.05f, COLOR_WHITE);
}

static void update(void* model)
{
    (void)model;
    s_model.line_count = 0;
    s_model.has_arrow = false;
    settings_t s;
    settings_get(&s);
    const bool miles = s.use_miles;
    const float unit = miles ? KM_PER_MILE : 1.0f;
    const lv_color_t grey = lv_color_make(150, 150, 150);
    const lv_color_t cyan = lv_color_make(90, 200, 255);
    char line[48];

    target_t t;
    if (!select_target(&s, &t))
    {
        add_line("No aircraft", 108, 200, 1.2f, COLOR_WHITE);
        snprintf(line,
                 sizeof(line),
                 "within %.0f %s",
                 (double)(geo_fetch_radius_km(&s) / unit),
                 miles ? "mi" : "km");
        add_line(line, 136, 200, 0.85f, grey);
        return;
    }

    const route_t route = flights_route(t.plane.callsign);
    set_arrow(t.dx_km, t.dy_km);
    add_line(t.plane.callsign, 36, 110, 1.35f, COLOR_WHITE);
    if (route.status == ROUTE_FOUND)
    {
        add_line(route.airline, 60, 150, 0.85f, grey);
    }
    add_route(&route);
    add_line(t.plane.type, 164, 160, 0.95f, cyan);

    char speed[16] = "";
    if (t.plane.gs_knots > 0.0f)
    {
        snprintf(speed,
                 sizeof(speed),
                 "%.0f %s",
                 (double)(t.plane.gs_knots * 1.852f / unit),
                 miles ? "mph" : "km/h");
    }
    snprintf(line,
             sizeof(line),
             "%s%s%s",
             t.plane.alt,
             t.plane.alt[0] != '\0' && speed[0] != '\0' ? "  " : "",
             speed);
    add_line(line, 185, 166, 0.85f, COLOR_WHITE);
    snprintf(line,
             sizeof(line),
             "%.1f %s away",
             (double)(t.dist_km / unit),
             miles ? "mi" : "km");
    add_line(line, 207, 100, 0.9f, cyan);
}

/**
 * Centered text: the largest font from `scale` down to 70 % of it that fits
 * `max_w`; still too wide, it is truncated with "..".
 */
static void draw_fitted(lv_layer_t* layer, const fitted_line_t* line)
{
    const int px_max = (int)lroundf(BASE_FONT_PX * line->scale);
    const int px_min = (int)ceilf(BASE_FONT_PX * line->scale * 0.7f);
    int px = font_size(px_max);
    while (text_width(px, line->text) > line->max_w)
    {
        const int smaller = font_smaller(px);
        if (smaller == 0 || smaller < px_min)
        {
            break;
        }
        px = smaller;
    }
    char buf[sizeof(line->text)];
    strlcpy(buf, line->text, sizeof(buf));
    size_t len = strlen(buf);
    while (text_width(px, buf) > line->max_w && len > 3)
    {
        --len;
        strcpy(&buf[len - 2], "..");
    }
    text_draw(layer,
              px,
              buf,
              line->color,
              CENTER_X,
              line->y,
              TEXT_MIDDLE_CENTER,
              NULL);
}

static void draw(lv_layer_t* layer, void* model)
{
    const plane_model_t* m = model;
    if (m->has_arrow)
    {
        draw_triangle(layer, m->arrow, COLOR_ARROW);
    }
    for (size_t i = 0; i < m->line_count; ++i)
    {
        draw_fitted(layer, &m->lines[i]);
    }
}

lv_obj_t* plane_view_create(void)
{
    return view_create(COLOR_BLACK, draw, update, &s_model, VIEW_REFRESH_MS);
}
