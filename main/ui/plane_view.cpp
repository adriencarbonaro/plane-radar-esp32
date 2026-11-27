#include "ui/plane_view.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "hardware/display.h"
#include "hardware/display_font.h"
#include "platform.h"
#include "services/adsb_client.h"
#include "services/route_client.h"
#include "ui/radar_display.h"
#include "ui/radar_range.h"

namespace ui
{
namespace
{

using services::adsb::Aircraft;
using services::route::Route;
using services::route::Status;

constexpr int kCx = 120;
constexpr int kCy = 120;
constexpr float kKmPerMile = 1.609344f;

/** Callsign on screen, so the view does not jump between aircraft. */
char s_selected[9];

struct Target
{
    Aircraft plane;
    float dx_km;
    float dy_km;
    float dist_km;
};

/**
 * Nearest aircraft, with hysteresis: switch only when another one is clearly
 * closer, or when the current one is gone.
 */
bool selectTarget(Target* out)
{
    static Aircraft planes[services::adsb::kMaxAircraft];
    unsigned long base_ms = 0;
    const size_t n =
        services::adsb::snapshotAircraft(planes,
                                         services::adsb::kMaxAircraft,
                                         &base_ms);
    if (base_ms == 0 || millis() - base_ms > config::kPlaneViewStaleMs)
    {
        return false;
    }

    const float max_km = radar::fetchRadiusKm();
    Target best = {};
    Target current = {};
    bool has_best = false;
    bool has_current = false;
    for (size_t i = 0; i < n; ++i)
    {
        Target t = {};
        t.plane = planes[i];
        aircraftOffsetKm(planes[i], base_ms, &t.dx_km, &t.dy_km);
        t.dist_km = sqrtf(t.dx_km * t.dx_km + t.dy_km * t.dy_km);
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
        has_current &&
        best.dist_km > current.dist_km - config::kPlaneViewSwitchMarginKm;
    *out = keep ? current : best;
    strlcpy(s_selected, out->plane.callsign, sizeof(s_selected));
    return true;
}

/** Centered text, shrunk then truncated to fit the round screen. */
void drawFitted(lgfx::LGFXBase& gfx,
                const char* text,
                int y,
                int max_w,
                float size,
                uint16_t color)
{
    if (text[0] == '\0')
    {
        return;
    }
    char buf[48];
    strlcpy(buf, text, sizeof(buf));
    const float min_size = size * 0.7f;
    gfx.setTextSize(size);
    while (gfx.textWidth(buf) > max_w && size > min_size)
    {
        size -= 0.05f;
        gfx.setTextSize(size);
    }
    size_t len = strlen(buf);
    while (gfx.textWidth(buf) > max_w && len > 3)
    {
        --len;
        strcpy(&buf[len - 2], "..");
    }
    gfx.setTextColor(color, TFT_BLACK);
    gfx.drawString(buf, kCx, y);
}

/** Arrow on the rim pointing at the aircraft (north up). */
void drawBearingArrow(lgfx::LGFXBase& gfx, float dx_km, float dy_km)
{
    const float a = atan2f(dx_km, dy_km);
    const float sx = sinf(a);
    const float cy = -cosf(a);
    auto px = [&](float r, float side)
    { return kCx + static_cast<int>(lroundf(sx * r - cy * side)); };
    auto py = [&](float r, float side)
    { return kCy + static_cast<int>(lroundf(cy * r + sx * side)); };
    gfx.fillTriangle(px(118, 0),
                     py(118, 0),
                     px(105, 7),
                     py(105, 7),
                     px(105, -7),
                     py(105, -7),
                     // R/B swapped like the radar aircraft (BGR panel).
                     config::kDisplayRgbOrder ? gfx.color565(60, 60, 255)
                                              : gfx.color565(255, 60, 60));
}

bool isLocalAirport(const char* code)
{
    for (const char* local : config::kLocalAirports)
    {
        if (strcmp(code, local) == 0)
        {
            return true;
        }
    }
    return false;
}

void drawRoute(lgfx::LGFXBase& gfx, const Route& route)
{
    const uint16_t grey = gfx.color565(150, 150, 150);
    if (route.status != Status::kFound)
    {
        drawFitted(gfx,
                   route.status == Status::kPending ? "Looking up..."
                                                    : "Route unknown",
                   112,
                   190,
                   0.95f,
                   grey);
        return;
    }
    // Arriving at a home airport: the interesting city is the origin.
    const bool arriving = isLocalAirport(route.destination.code) &&
                          !isLocalAirport(route.origin.code);
    const auto& other = arriving ? route.origin : route.destination;
    drawFitted(gfx, arriving ? "from" : "to", 84, 150, 0.9f, grey);
    drawFitted(gfx,
               other.city[0] != '\0' ? other.city : other.code,
               111,
               196,
               1.6f,
               gfx.color565(255, 200, 0));
    char codes[16];
    snprintf(codes,
             sizeof(codes),
             "%s > %s",
             route.origin.code,
             route.destination.code);
    drawFitted(gfx, codes, 140, 170, 1.05f, TFT_WHITE);
}

void render(lgfx::LGFXBase& gfx)
{
    gfx.fillScreen(TFT_BLACK);
    displayFontEnsureLoaded(gfx);
    gfx.setTextDatum(textdatum_t::middle_center);
    const uint16_t cyan = gfx.color565(90, 200, 255);
    const uint16_t grey = gfx.color565(150, 150, 150);

    Target t;
    if (!selectTarget(&t))
    {
        drawFitted(gfx, "No aircraft", 108, 200, 1.2f, TFT_WHITE);
        char radius[32];
        const bool miles = radar::useMiles();
        snprintf(radius,
                 sizeof(radius),
                 "within %.0f %s",
                 static_cast<double>(radar::fetchRadiusKm() /
                                     (miles ? kKmPerMile : 1.0f)),
                 miles ? "mi" : "km");
        drawFitted(gfx, radius, 136, 200, 0.85f, grey);
        return;
    }

    const Route route = services::route::lookup(t.plane.callsign);

    drawBearingArrow(gfx, t.dx_km, t.dy_km);
    drawFitted(gfx, t.plane.callsign, 36, 110, 1.35f, TFT_WHITE);
    if (route.status == Status::kFound)
    {
        drawFitted(gfx, route.airline, 60, 150, 0.85f, grey);
    }
    drawRoute(gfx, route);

    const bool miles = radar::useMiles();
    const float unit = miles ? kKmPerMile : 1.0f;
    char line[40];
    drawFitted(gfx, t.plane.type, 164, 160, 0.95f, cyan);

    char speed[16] = "";
    if (t.plane.gs_knots > 0.0f)
    {
        snprintf(speed,
                 sizeof(speed),
                 "%.0f %s",
                 static_cast<double>(t.plane.gs_knots * 1.852f / unit),
                 miles ? "mph" : "km/h");
    }
    snprintf(line,
             sizeof(line),
             "%s%s%s",
             t.plane.alt,
             t.plane.alt[0] != '\0' && speed[0] != '\0' ? "  " : "",
             speed);
    drawFitted(gfx, line, 185, 166, 0.85f, TFT_WHITE);

    snprintf(line,
             sizeof(line),
             "%.1f %s away",
             static_cast<double>(t.dist_km / unit),
             miles ? "mi" : "km");
    drawFitted(gfx, line, 207, 100, 0.9f, cyan);
}

}  // namespace

void planeViewDraw()
{
    lgfx::LGFX_Sprite* frame = frameSprite();
    if (frame != nullptr)
    {
        render(*frame);
        frame->pushSprite(0, 0);
    }
    else
    {
        render(tft);
    }
    tft.setTextDatum(textdatum_t::top_left);
}

}  // namespace ui
