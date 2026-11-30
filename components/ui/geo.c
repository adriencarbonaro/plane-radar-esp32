#include <math.h>

#include "ui.h"
#include "ui_internal.h"

#define KM_PER_DEG 111.0f
#define KM_PER_KNOT_HOUR 1.852f
#define DEG_TO_RAD 0.01745329252f

float geo_outer_km(const settings_t* s)
{
    return settings_range_ring3_km(s->range_index) * RING3_TO_OUTER;
}

float geo_fetch_radius_km(const settings_t* s)
{
    const float screen_r_px = (float)(CENTER_X - BEYOND_RING_SCREEN_MARGIN_PX);
    return geo_outer_km(s) * (screen_r_px / (float)GRID_OUTER_RADIUS);
}

float ui_fetch_radius_km(void)
{
    settings_t s;
    settings_get(&s);
    return geo_fetch_radius_km(&s);
}

void geo_offset_km(const settings_t* s,
                   float lat,
                   float lon,
                   float* dx_km,
                   float* dy_km,
                   float* dist_km)
{
    // Longitude degrees shrink toward the poles: scale by cos(latitude) so
    // east-west distances are not overstated away from the equator.
    const float center_lat_rad = (float)s->lat * DEG_TO_RAD;
    *dx_km = (lon - (float)s->lon) * KM_PER_DEG * cosf(center_lat_rad);
    *dy_km = (lat - (float)s->lat) * KM_PER_DEG;
    *dist_km = sqrtf(*dx_km * *dx_km + *dy_km * *dy_km);
}

void geo_extrapolate(const aircraft_t* plane,
                     int64_t fetched_us,
                     int64_t now_us,
                     float* lat,
                     float* lon)
{
    *lat = plane->lat;
    *lon = plane->lon;
    if (fetched_us == 0 || plane->gs_knots <= 0.0f)
    {
        return;
    }
    // Elapsed since the fix was measured: since the fetch, plus its age then.
    const int64_t elapsed_ms = (now_us - fetched_us) / 1000 + plane->pos_age_ms;
    const float dist_km =
        plane->gs_knots * KM_PER_KNOT_HOUR * (float)elapsed_ms / 3600000.0f;
    if (dist_km <= 0.0f)
    {
        return;
    }
    // Same flat projection as geo_offset_km(), so it round-trips.
    const float rad = plane->track_deg * DEG_TO_RAD;  // 0 = N, 90 = E
    *lat = plane->lat + dist_km * cosf(rad) / KM_PER_DEG;
    *lon = plane->lon + dist_km * sinf(rad) / KM_PER_DEG;
}

void geo_to_screen(float outer_km, float dx_km, float dy_km, int* x, int* y)
{
    const float px_per_km = (float)GRID_OUTER_RADIUS / outer_km;
    *x = CENTER_X + (int)lroundf(dx_km * px_per_km);
    *y = CENTER_Y - (int)lroundf(dy_km * px_per_km);
}

int geo_dist_sq_from_center(int x, int y)
{
    const int dx = x - CENTER_X;
    const int dy = y - CENTER_Y;
    return dx * dx + dy * dy;
}

void geo_clip_to_outer_ring(int x0, int y0, int* x1, int* y1)
{
    const int max_r_sq = GRID_OUTER_RADIUS * GRID_OUTER_RADIUS;
    if (geo_dist_sq_from_center(*x1, *y1) <= max_r_sq)
    {
        return;
    }
    const int dx = *x1 - x0;
    const int dy = *y1 - y0;
    for (int step = 0; step < 20; ++step)
    {
        const float t = 1.0f - 0.05f * (float)step;
        const int px = x0 + (int)lroundf((float)dx * t);
        const int py = y0 + (int)lroundf((float)dy * t);
        if (geo_dist_sq_from_center(px, py) <= max_r_sq)
        {
            *x1 = px;
            *y1 = py;
            return;
        }
    }
    *x1 = x0;
    *y1 = y0;
}
