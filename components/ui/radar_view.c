#include <esp_timer.h>

#include <math.h>
#include <string.h>

#include "data/large_airports.h"
#include "ui_internal.h"

#define DEG_TO_RAD 0.01745329252f
#define MAX_RUNWAY_LINES 96

typedef struct
{
    int16_t x0;
    int16_t y0;
    int16_t x1;
    int16_t y1;
} segment_t;

typedef struct
{
    int16_t x;  // bottom center of the label
    int16_t y;
    char ident[5];
} airport_label_t;

typedef struct
{
    int16_t x;
    int16_t y;
} point16_t;

typedef struct
{
    lv_point_t triangle[3];
    bool has_vector;
    segment_t vector;
    // Tag: three lines, anchored on the side facing the center.
    int16_t tag_x;
    int16_t tag_y;
    bool tag_right_aligned;
    char callsign[9];
    char type[5];
    char alt[12];
} plane_item_t;

/** Everything drawn by the radar, computed every VIEW_REFRESH_MS. */
typedef struct
{
    char scale_label[12];
    segment_t runways[MAX_RUNWAY_LINES];
    size_t runway_count;
    airport_label_t labels[MAX_AIRPORT_LABELS];
    size_t label_count;
    point16_t dots[FLIGHTS_MAX_AIRCRAFT];  // beyond the outer ring
    size_t dot_count;
    plane_item_t planes[FLIGHTS_MAX_AIRCRAFT];  // farthest first
    size_t plane_count;
} radar_model_t;

static radar_model_t s_model;

// --- Runways
// ------------------------------------------------------------------

static float e7_to_deg(int32_t e7) { return (float)e7 * 1e-7f; }

static void lat_lon_to_screen(const settings_t* s,
                              float outer_km,
                              float lat,
                              float lon,
                              int* x,
                              int* y)
{
    float dx = 0.0f;
    float dy = 0.0f;
    float dist = 0.0f;
    geo_offset_km(s, lat, lon, &dx, &dy, &dist);
    geo_to_screen(outer_km, dx, dy, x, y);
}

static bool segment_intersects_disc(int x0, int y0, int x1, int y1)
{
    const int r_sq = GRID_OUTER_RADIUS * GRID_OUTER_RADIUS;
    if (geo_dist_sq_from_center(x0, y0) <= r_sq ||
        geo_dist_sq_from_center(x1, y1) <= r_sq)
    {
        return true;
    }
    const int dx = x1 - x0;
    const int dy = y1 - y0;
    const int fx = x0 - CENTER_X;
    const int fy = y0 - CENTER_Y;
    const int a = dx * dx + dy * dy;
    if (a == 0)
    {
        return false;
    }
    const int b = 2 * (fx * dx + fy * dy);
    const int c = fx * fx + fy * fy - r_sq;
    int disc = b * b - 4 * a * c;
    if (disc < 0)
    {
        return false;
    }
    disc = (int)sqrtf((float)disc);
    const float inv2a = 1.0f / (2.0f * (float)a);
    const float t0 = (-(float)b - (float)disc) * inv2a;
    const float t1 = (-(float)b + (float)disc) * inv2a;
    return (t0 >= 0.0f && t0 <= 1.0f) || (t1 >= 0.0f && t1 <= 1.0f);
}

/** Moves a point outside the outer ring onto it, toward the center. */
static void clip_onto_outer_ring(int* x, int* y)
{
    const int dx = *x - CENTER_X;
    const int dy = *y - CENTER_Y;
    const int d_sq = dx * dx + dy * dy;
    const int r = GRID_OUTER_RADIUS;
    if (d_sq <= r * r || d_sq == 0)
    {
        return;
    }
    const float scale = (float)r / sqrtf((float)d_sq);
    *x = CENTER_X + (int)lroundf((float)dx * scale);
    *y = CENTER_Y + (int)lroundf((float)dy * scale);
}

/** Label just outside the airport, away from the center. */
static void label_position(int ax, int ay, int* lx, int* ly)
{
    const int dx = ax - CENTER_X;
    const int dy = ay - CENTER_Y;
    const float len = sqrtf((float)(dx * dx + dy * dy));
    if (len < 1.0f)
    {
        *lx = ax;
        *ly = ay - RUNWAY_LABEL_GAP_PX;
        return;
    }
    *lx = ax + (int)lroundf((float)dx / len * RUNWAY_LABEL_GAP_PX);
    *ly = ay + (int)lroundf((float)dy / len * RUNWAY_LABEL_GAP_PX);
}

/** Runways of the large airports within the fetch radius. */
static void compute_runways(const settings_t* s, float outer_km)
{
    static bool in_range[AIRPORT_COUNT];
    static bool checked[AIRPORT_COUNT];
    static bool labelled[AIRPORT_COUNT];
    memset(checked, 0, sizeof(checked));
    memset(labelled, 0, sizeof(labelled));
    const float radius_km = geo_fetch_radius_km(s);

    for (size_t i = 0; i < RUNWAY_COUNT; ++i)
    {
        const runway_t* rw = &runways[i];
        const uint16_t ap = rw->airport_idx;
        if (!checked[ap])
        {
            float dx = 0.0f;
            float dy = 0.0f;
            float dist = 0.0f;
            geo_offset_km(s,
                          e7_to_deg(airports[ap].lat_e7),
                          e7_to_deg(airports[ap].lon_e7),
                          &dx,
                          &dy,
                          &dist);
            in_range[ap] = dist <= radius_km;
            checked[ap] = true;
        }
        if (!in_range[ap] || s_model.runway_count >= MAX_RUNWAY_LINES)
        {
            continue;
        }
        int x0 = 0;
        int y0 = 0;
        int x1 = 0;
        int y1 = 0;
        lat_lon_to_screen(s,
                          outer_km,
                          e7_to_deg(rw->le_lat_e7),
                          e7_to_deg(rw->le_lon_e7),
                          &x0,
                          &y0);
        lat_lon_to_screen(s,
                          outer_km,
                          e7_to_deg(rw->he_lat_e7),
                          e7_to_deg(rw->he_lon_e7),
                          &x1,
                          &y1);
        if (!segment_intersects_disc(x0, y0, x1, y1))
        {
            continue;
        }
        geo_clip_to_outer_ring(x0, y0, &x1, &y1);
        geo_clip_to_outer_ring(x1, y1, &x0, &y0);
        s_model.runways[s_model.runway_count++] = (segment_t){x0, y0, x1, y1};

        if (labelled[ap] || s_model.label_count >= MAX_AIRPORT_LABELS)
        {
            continue;
        }
        labelled[ap] = true;
        int ax = 0;
        int ay = 0;
        lat_lon_to_screen(s,
                          outer_km,
                          e7_to_deg(airports[ap].lat_e7),
                          e7_to_deg(airports[ap].lon_e7),
                          &ax,
                          &ay);
        clip_onto_outer_ring(&ax, &ay);
        airport_label_t* label = &s_model.labels[s_model.label_count++];
        int lx = 0;
        int ly = 0;
        label_position(ax, ay, &lx, &ly);
        label->x = (int16_t)lx;
        label->y = (int16_t)ly;
        memcpy(label->ident, airports[ap].ident, sizeof(label->ident));
    }
}

// --- Aircraft
// -------------------------------------------------------------------

static int speed_line_length_px(float gs_knots)
{
    if (gs_knots <= 0.0f)
    {
        return 0;
    }
    // Fixed screen scale, not tied to the current range.
    const float km = gs_knots * 1.852f * AIRCRAFT_TRACK_HORIZON_S / 3600.0f;
    const float px = km * GRID_OUTER_RADIUS / AIRCRAFT_TRACK_REF_OUTER_KM *
                     AIRCRAFT_TRACK_LENGTH_SCALE;
    const int len = (int)(px + 0.5f);
    return len < AIRCRAFT_SPEED_LINE_MIN_PX ? AIRCRAFT_SPEED_LINE_MIN_PX : len;
}

static void nose_tip(int cx, int cy, float heading_deg, int* x, int* y)
{
    const float rad = heading_deg * DEG_TO_RAD;
    *x = cx + (int)lroundf(sinf(rad) * AIRCRAFT_NOSE_LEN_PX);
    *y = cy - (int)lroundf(cosf(rad) * AIRCRAFT_NOSE_LEN_PX);
}

static void heading_triangle(int cx, int cy, float heading_deg, lv_point_t p[3])
{
    const float rad = heading_deg * DEG_TO_RAD;
    const float sin_h = sinf(rad);
    const float cos_h = cosf(rad);
    int tip_x = 0;
    int tip_y = 0;
    nose_tip(cx, cy, heading_deg, &tip_x, &tip_y);
    const int base_x = cx - (int)lroundf(sin_h * AIRCRAFT_TAIL_LEN_PX);
    const int base_y = cy + (int)lroundf(cos_h * AIRCRAFT_TAIL_LEN_PX);
    const int wing_x = (int)lroundf(cos_h * AIRCRAFT_TAIL_HALF_PX);
    const int wing_y = (int)lroundf(sin_h * AIRCRAFT_TAIL_HALF_PX);
    p[0] = (lv_point_t){tip_x, tip_y};
    p[1] = (lv_point_t){base_x + wing_x, base_y + wing_y};
    p[2] = (lv_point_t){base_x - wing_x, base_y - wing_y};
}

/** Track vector from the nose; false when there is nothing to draw. */
static bool speed_vector(int cx, int cy, const aircraft_t* a, segment_t* out)
{
    const int len = speed_line_length_px(a->gs_knots);
    if (len <= 0)
    {
        return false;
    }
    int tip_x = 0;
    int tip_y = 0;
    nose_tip(cx, cy, a->nose_deg, &tip_x, &tip_y);
    const float rad = a->track_deg * DEG_TO_RAD;
    int ex = tip_x + (int)lroundf(sinf(rad) * len);
    int ey = tip_y - (int)lroundf(cosf(rad) * len);
    geo_clip_to_outer_ring(tip_x, tip_y, &ex, &ey);
    *out = (segment_t){tip_x, tip_y, ex, ey};
    return ex != tip_x || ey != tip_y;
}

static int max3(int a, int b, int c)
{
    const int m = a > b ? a : b;
    return m > c ? m : c;
}

/** Tag beside the symbol, on the side facing the center, kept on screen. */
static void place_tag(plane_item_t* item, int x, int y)
{
    const int block_w = max3(text_width(FONT_TAG, item->callsign),
                             text_width(FONT_TAG, item->type),
                             text_width(FONT_TAG, item->alt));
    const int block_h = text_height(FONT_TAG) * 3;
    const int symbol_half = AIRCRAFT_NOSE_LEN_PX + AIRCRAFT_TAIL_HALF_PX;
    int ty = y - block_h / 2;
    ty = ty < 1 ? 1 : ty;
    ty = ty > SCREEN_SIZE - block_h - 1 ? SCREEN_SIZE - block_h - 1 : ty;

    item->tag_right_aligned = x >= CENTER_X;
    int tx = 0;
    if (!item->tag_right_aligned)
    {
        tx = x + symbol_half + AIRCRAFT_LABEL_GAP_PX;
        tx = tx > SCREEN_SIZE - block_w - 1 ? SCREEN_SIZE - block_w - 1 : tx;
    }
    else
    {
        tx = x - symbol_half - AIRCRAFT_LABEL_GAP_PX;
        tx = tx < block_w + 1 ? block_w + 1 : tx;
    }
    item->tag_x = (int16_t)tx;
    item->tag_y = (int16_t)ty;
}

typedef struct
{
    size_t index;
    int x;
    int y;
    int dist_sq;
} sort_item_t;

/** Farthest first, so the nearer aircraft are drawn on top. */
static void sort_far_first(sort_item_t* items, size_t count)
{
    for (size_t i = 1; i < count; ++i)
    {
        const sort_item_t key = items[i];
        size_t j = i;
        while (j > 0 && items[j - 1].dist_sq < key.dist_sq)
        {
            items[j] = items[j - 1];
            --j;
        }
        items[j] = key;
    }
}

static void compute_aircraft(const settings_t* s, float outer_km)
{
    static aircraft_t planes[FLIGHTS_MAX_AIRCRAFT];
    int64_t fetched_us = 0;
    const size_t n =
        flights_snapshot(planes, FLIGHTS_MAX_AIRCRAFT, &fetched_us);
    const int64_t now_us = esp_timer_get_time();
    const float inner_max_km =
        outer_km * (float)(GRID_OUTER_RADIUS - AIRCRAFT_INSIDE_RING_INSET_PX) /
        (float)GRID_OUTER_RADIUS;
    const int rim_r = CENTER_X - BEYOND_RING_SCREEN_MARGIN_PX;

    static sort_item_t inside[FLIGHTS_MAX_AIRCRAFT];
    static sort_item_t beyond[FLIGHTS_MAX_AIRCRAFT];
    size_t inside_count = 0;
    size_t beyond_count = 0;
    for (size_t i = 0; i < n; ++i)
    {
        float lat = 0.0f;
        float lon = 0.0f;
        geo_extrapolate(&planes[i], fetched_us, now_us, &lat, &lon);
        float dx = 0.0f;
        float dy = 0.0f;
        float dist = 0.0f;
        geo_offset_km(s, lat, lon, &dx, &dy, &dist);
        sort_item_t item = {.index = i};
        if (dist <= inner_max_km)
        {
            geo_to_screen(outer_km, dx, dy, &item.x, &item.y);
            item.dist_sq = geo_dist_sq_from_center(item.x, item.y);
            inside[inside_count++] = item;
        }
        else if (dist >= 0.01f)
        {
            // Rim dot in the true direction, whatever the distance.
            const float angle = atan2f(dx, dy);
            item.x = CENTER_X + (int)lroundf(sinf(angle) * rim_r);
            item.y = CENTER_Y - (int)lroundf(cosf(angle) * rim_r);
            item.dist_sq = geo_dist_sq_from_center(item.x, item.y);
            beyond[beyond_count++] = item;
        }
    }

    sort_far_first(beyond, beyond_count);
    for (size_t i = 0; i < beyond_count; ++i)
    {
        s_model.dots[i] =
            (point16_t){(int16_t)beyond[i].x, (int16_t)beyond[i].y};
    }
    s_model.dot_count = beyond_count;

    sort_far_first(inside, inside_count);
    for (size_t i = 0; i < inside_count; ++i)
    {
        const aircraft_t* a = &planes[inside[i].index];
        plane_item_t* item = &s_model.planes[i];
        const int x = inside[i].x;
        const int y = inside[i].y;
        heading_triangle(x, y, a->nose_deg, item->triangle);
        item->has_vector = speed_vector(x, y, a, &item->vector);
        memcpy(item->callsign, a->callsign, sizeof(item->callsign));
        memcpy(item->type, a->type, sizeof(item->type));
        memcpy(item->alt, a->alt, sizeof(item->alt));
        place_tag(item, x, y);
    }
    s_model.plane_count = inside_count;
}

static void update(void* model)
{
    (void)model;
    settings_t s;
    settings_get(&s);
    const float outer_km = geo_outer_km(&s);
    settings_range_label(s.range_index,
                         s.use_miles,
                         s_model.scale_label,
                         sizeof(s_model.scale_label));
    s_model.runway_count = 0;
    s_model.label_count = 0;
    if (s.show_runways)
    {
        compute_runways(&s, outer_km);
    }
    compute_aircraft(&s, outer_km);
}

// --- Drawing
// --------------------------------------------------------------------

static void draw_grid(lv_layer_t* layer)
{
    for (int i = 1; i <= RING_COUNT; ++i)
    {
        draw_ring(layer,
                  CENTER_X,
                  CENTER_Y,
                  GRID_OUTER_RADIUS * i / RING_COUNT,
                  GRID_STROKE_WIDTH,
                  COLOR_GRID);
    }
    const int r = GRID_OUTER_RADIUS;
    draw_line(layer,
              CENTER_X,
              CENTER_Y - r,
              CENTER_X,
              CENTER_Y + r,
              GRID_STROKE_WIDTH,
              COLOR_GRID);
    draw_line(layer,
              CENTER_X - r,
              CENTER_Y,
              CENTER_X + r,
              CENTER_Y,
              GRID_STROKE_WIDTH,
              COLOR_GRID);
}

static void draw_runways(lv_layer_t* layer, const radar_model_t* m)
{
    for (size_t i = 0; i < m->runway_count; ++i)
    {
        const segment_t* r = &m->runways[i];
        draw_line(layer,
                  r->x0,
                  r->y0,
                  r->x1,
                  r->y1,
                  RUNWAY_LINE_WIDTH,
                  COLOR_RUNWAY);
    }
    const lv_color_t bg = COLOR_BACKGROUND;
    for (size_t i = 0; i < m->label_count; ++i)
    {
        const airport_label_t* l = &m->labels[i];
        const int tw = text_width(FONT_RUNWAY, l->ident);
        const int th = text_height(FONT_RUNWAY);
        draw_fill(layer, l->x - tw / 2 - 2, l->y - th - 1, tw + 4, th + 1, bg);
        // Drawn three times, one pixel apart: bolder.
        for (int dx = -1; dx <= 1; ++dx)
        {
            text_draw(layer,
                      FONT_RUNWAY,
                      l->ident,
                      COLOR_RUNWAY_LABEL,
                      l->x + dx,
                      l->y,
                      TEXT_BOTTOM_CENTER,
                      NULL);
        }
    }
}

static void draw_labels(lv_layer_t* layer, const radar_model_t* m)
{
    const lv_color_t bg = COLOR_BACKGROUND;
    const int edge = SCREEN_SIZE - 1;
    text_draw(layer,
              FONT_CARDINAL,
              "N",
              COLOR_LABEL,
              CENTER_X,
              CARDINAL_NORTH_OFFSET_Y,
              TEXT_TOP_CENTER,
              &bg);
    text_draw(layer,
              FONT_CARDINAL,
              "S",
              COLOR_LABEL,
              CENTER_X,
              edge + CARDINAL_SOUTH_OFFSET_Y,
              TEXT_BOTTOM_CENTER,
              &bg);
    text_draw(layer,
              FONT_CARDINAL,
              "W",
              COLOR_LABEL,
              0,
              CENTER_Y,
              TEXT_MIDDLE_LEFT,
              &bg);
    text_draw(layer,
              FONT_CARDINAL,
              "E",
              COLOR_LABEL,
              edge,
              CENTER_Y,
              TEXT_MIDDLE_RIGHT,
              &bg);

    // Range of ring 3, on the east spoke, on a background patch.
    const int x = CENTER_X + GRID_OUTER_RADIUS - SCALE_GAP_FROM_OUTER_RING;
    const int tw = text_width(FONT_SCALE, m->scale_label);
    const int th = text_height(FONT_SCALE);
    draw_fill(layer, x - tw - 3, CENTER_Y - th / 2 - 2, tw + 6, th + 4, bg);
    text_draw(layer,
              FONT_SCALE,
              m->scale_label,
              COLOR_GRID,
              x,
              CENTER_Y,
              TEXT_MIDDLE_RIGHT,
              NULL);
}

static void draw_aircraft(lv_layer_t* layer, const radar_model_t* m)
{
    for (size_t i = 0; i < m->dot_count; ++i)
    {
        draw_circle(layer,
                    m->dots[i].x,
                    m->dots[i].y,
                    BEYOND_RING_DOT_RADIUS_PX,
                    COLOR_AIRCRAFT);
    }
    for (size_t i = 0; i < m->plane_count; ++i)
    {
        const plane_item_t* p = &m->planes[i];
        if (p->has_vector)
        {
            draw_line(layer,
                      p->vector.x0,
                      p->vector.y0,
                      p->vector.x1,
                      p->vector.y1,
                      AIRCRAFT_TRACK_LINE_WIDTH,
                      COLOR_TRACK_VECTOR);
        }
        draw_triangle(layer, p->triangle, COLOR_AIRCRAFT);
    }
    // Tags last: above every symbol.
    const lv_color_t bg = COLOR_BACKGROUND;
    const int line_h = text_height(FONT_TAG);
    for (size_t i = 0; i < m->plane_count; ++i)
    {
        const plane_item_t* p = &m->planes[i];
        const text_anchor_t anchor =
            p->tag_right_aligned ? TEXT_TOP_RIGHT : TEXT_TOP_LEFT;
        text_draw(layer,
                  FONT_TAG,
                  p->callsign,
                  COLOR_LABEL,
                  p->tag_x,
                  p->tag_y,
                  anchor,
                  &bg);
        text_draw(layer,
                  FONT_TAG,
                  p->type,
                  COLOR_TAG_TYPE,
                  p->tag_x,
                  p->tag_y + line_h,
                  anchor,
                  &bg);
        text_draw(layer,
                  FONT_TAG,
                  p->alt,
                  COLOR_TAG_ALTITUDE,
                  p->tag_x,
                  p->tag_y + 2 * line_h,
                  anchor,
                  &bg);
    }
}

static void draw(lv_layer_t* layer, void* model)
{
    const radar_model_t* m = model;
    draw_grid(layer);
    draw_runways(layer, m);
    draw_circle(layer, CENTER_X, CENTER_Y, CENTER_DOT_RADIUS, COLOR_CENTER);
    draw_labels(layer, m);
    draw_aircraft(layer, m);
}

lv_obj_t* radar_view_create(void)
{
    return view_create(COLOR_BACKGROUND,
                       draw,
                       update,
                       &s_model,
                       VIEW_REFRESH_MS);
}
