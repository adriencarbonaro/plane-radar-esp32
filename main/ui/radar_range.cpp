#include "ui/radar_range.h"

#include "ui/radar_theme.h"

#include <esp_log.h>

#include "services/settings_store.h"
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ui::radar
{

namespace
{

constexpr char kPrefsNamespace[] = "planeradar";
constexpr char kPrefsRangeKey[] = "rangeIdx";
constexpr char kPrefsMilesKey[] = "useMiles";
constexpr char kPrefsRunwaysKey[] = "showRwys";
constexpr uint8_t kDefaultRangeIndex = 3;  // 10 km ring
constexpr float kKmPerMile = 1.609344f;

uint8_t s_range_index = kDefaultRangeIndex;
bool s_use_miles = false;
bool s_show_runways = true;
bool s_plane_view = false;
constexpr char kPrefsViewKey[] = "planeView";

void saveRangeIndex()
{
    services::Settings prefs(kPrefsNamespace, false);
    prefs.putU8(kPrefsRangeKey, s_range_index);
}

void saveUseMiles()
{
    services::Settings prefs(kPrefsNamespace, false);
    prefs.putBool(kPrefsMilesKey, s_use_miles);
}

void saveShowRunways()
{
    services::Settings prefs(kPrefsNamespace, false);
    prefs.putBool(kPrefsRunwaysKey, s_show_runways);
}

bool portalCheckboxChecked(const char* value)
{
    return value != nullptr && strcmp(value, "T") == 0;
}

}  // namespace

void rangeInit()
{
    const services::Settings prefs(kPrefsNamespace, true);
    const uint8_t saved = prefs.getU8(kPrefsRangeKey, kDefaultRangeIndex);
    s_range_index = (saved < kRangePresetCount) ? saved : kDefaultRangeIndex;
    s_use_miles = prefs.getBool(kPrefsMilesKey, false);
    s_show_runways = prefs.getBool(kPrefsRunwaysKey, true);
    s_plane_view = prefs.getBool(kPrefsViewKey, false);
}

void rangeNext()
{
    s_range_index =
        static_cast<uint8_t>((s_range_index + 1) % kRangePresetCount);
    saveRangeIndex();
}

const RangePreset& rangeCurrent() { return kRangePresets[s_range_index]; }

uint8_t rangeIndex() { return s_range_index; }

float fetchRadiusKm()
{
    const float outer_km = rangeCurrent().outer_km;
    const float screen_r_px =
        static_cast<float>(kCenterX - kBeyondRingScreenMarginPx);
    return outer_km * (screen_r_px / static_cast<float>(kGridOuterRadius));
}

bool planeViewSelected() { return s_plane_view; }

void toggleView()
{
    s_plane_view = !s_plane_view;
    services::Settings prefs(kPrefsNamespace, false);
    prefs.putBool(kPrefsViewKey, s_plane_view);
}

bool useMiles() { return s_use_miles; }

bool showRunways() { return s_show_runways; }

void saveMilesFromPortal(const char* checkbox_value)
{
    s_use_miles = portalCheckboxChecked(checkbox_value);
    saveUseMiles();
    ESP_LOGI("range", "Distance units: %s", s_use_miles ? "miles" : "km");
}

void saveRunwaysFromPortal(const char* checkbox_value)
{
    s_show_runways = portalCheckboxChecked(checkbox_value);
    saveShowRunways();
    ESP_LOGI("range", "Runway overlay: %s", s_show_runways ? "on" : "off");
}

void saveRangeFromPortal(const char* select_value)
{
    if (select_value == nullptr || select_value[0] < '0' ||
        select_value[0] > '9' || select_value[1] != '\0' ||
        static_cast<size_t>(select_value[0] - '0') >= kRangePresetCount)
    {
        ESP_LOGW("range", "Invalid range in portal - keeping current range");
        return;
    }
    s_range_index = static_cast<uint8_t>(select_value[0] - '0');
    saveRangeIndex();
    char label[12];
    formatCurrentRing3Label(label, sizeof(label));
    ESP_LOGI("range",
             "Range: %s (outer ~%.0f km)",
             label,
             static_cast<double>(rangeCurrent().outer_km));
}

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
    formatRing3Label(buf, len, rangeCurrent().ring3_km, s_use_miles);
}

void unitsReset()
{
    s_use_miles = false;
    s_show_runways = true;
    services::Settings prefs(kPrefsNamespace, false);
    prefs.remove(kPrefsMilesKey);
    prefs.remove(kPrefsRunwaysKey);
}

}  // namespace ui::radar
