#include "ui/radar_range.h"

#include <cmath>
#include <cstdio>

#include "settings.h"
#include "ui/radar_theme.h"

namespace ui::radar
{

namespace
{

constexpr float kKmPerMile = 1.609344f;

settings_t current()
{
    settings_t s;
    settings_get(&s);
    return s;
}

}  // namespace

// range_index is validated by settings against SETTINGS_RANGE_COUNT.
const RangePreset& rangeCurrent()
{
    return kRangePresets[current().range_index];
}

float fetchRadiusKm()
{
    const float outer_km = rangeCurrent().outer_km;
    const float screen_r_px =
        static_cast<float>(kCenterX - kBeyondRingScreenMarginPx);
    return outer_km * (screen_r_px / static_cast<float>(kGridOuterRadius));
}

bool useMiles() { return current().use_miles; }

bool showRunways() { return current().show_runways; }

void formatRing3Label(char* buf, size_t len, float ring3_km, bool use_miles)
{
    if (use_miles)
    {
        const int mi = static_cast<int>(lroundf(ring3_km / kKmPerMile));
        snprintf(buf, len, "%dmi", mi);
    }
    else
    {
        const int km = static_cast<int>(lroundf(ring3_km));
        snprintf(buf, len, "%dkm", km);
    }
}

void formatCurrentRing3Label(char* buf, size_t len)
{
    const settings_t s = current();
    formatRing3Label(buf,
                     len,
                     kRangePresets[s.range_index].ring3_km,
                     s.use_miles);
}

}  // namespace ui::radar
