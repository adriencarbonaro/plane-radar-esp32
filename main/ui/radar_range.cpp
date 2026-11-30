#include "ui/radar_range.h"

#include "settings.h"
#include "ui/radar_theme.h"

namespace ui::radar
{

namespace
{

settings_t current()
{
    settings_t s;
    settings_get(&s);
    return s;
}

}  // namespace

RangePreset rangeCurrent()
{
    const float ring3_km = settings_range_ring3_km(current().range_index);
    return {ring3_km, ring3_km * kRing3ToOuterKm};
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

void formatCurrentRing3Label(char* buf, size_t len)
{
    const settings_t s = current();
    settings_range_label(s.range_index, s.use_miles, buf, len);
}

}  // namespace ui::radar
