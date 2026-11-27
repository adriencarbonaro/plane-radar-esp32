#include "services/radar_location.h"

#include <esp_log.h>

#include <cmath>
#include <cstdlib>
#include <cstring>

#include "config.h"
#include "services/settings_store.h"

namespace services::location
{

namespace
{

constexpr char kPrefsNamespace[] = "radar";
constexpr char kKeyLat[] = "lat";
constexpr char kKeyLon[] = "lon";

double s_lat = config::kDefaultRadarLat;
double s_lon = config::kDefaultRadarLon;

bool parseCoord(const char* text, double* out)
{
    if (text == nullptr || text[0] == '\0')
    {
        return false;
    }
    char* end = nullptr;
    const double v = strtod(text, &end);
    if (end == text || (end != nullptr && *end != '\0'))
    {
        return false;
    }
    *out = v;
    return true;
}

bool validLatLon(double lat, double lon)
{
    return lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
}

void persist(double lat, double lon)
{
    Settings prefs(kPrefsNamespace, false);
    prefs.putDouble(kKeyLat, lat);
    prefs.putDouble(kKeyLon, lon);
    s_lat = lat;
    s_lon = lon;
}

}  // namespace

void init()
{
    const Settings prefs(kPrefsNamespace, true);
    // NaN = missing: rejected by validLatLon().
    const double lat = prefs.getDouble(kKeyLat, NAN);
    const double lon = prefs.getDouble(kKeyLon, NAN);
    if (validLatLon(lat, lon))
    {
        s_lat = lat;
        s_lon = lon;
    }
}

double lat() { return s_lat; }

double lon() { return s_lon; }

bool saveFromStrings(const char* lat_str, const char* lon_str)
{
    double lat = 0.0;
    double lon = 0.0;
    if (!parseCoord(lat_str, &lat) || !parseCoord(lon_str, &lon))
    {
        return false;
    }
    if (!validLatLon(lat, lon))
    {
        return false;
    }
    persist(lat, lon);
    ESP_LOGI("location", "Radar location saved: %.6f, %.6f", lat, lon);
    return true;
}

void clear()
{
    Settings prefs(kPrefsNamespace, false);
    prefs.remove(kKeyLat);
    prefs.remove(kKeyLon);
    s_lat = config::kDefaultRadarLat;
    s_lon = config::kDefaultRadarLon;
}

}  // namespace services::location
