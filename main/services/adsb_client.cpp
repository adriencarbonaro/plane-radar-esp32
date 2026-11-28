#include "services/adsb_client.h"

#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>

#include <ArduinoJson.h>

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "platform.h"

namespace services::adsb
{

namespace
{

constexpr char kTag[] = "adsb";
constexpr char kApiBase[] = "https://opendata.adsb.fi/api/v3/lat/";
constexpr float kKmPerNm = 1.852f;
constexpr int kRequestTimeoutMs = 6000;

Aircraft s_aircraft[kMaxAircraft];
size_t s_aircraft_count = 0;
unsigned long s_last_update_ms = 0;
SemaphoreHandle_t s_mutex = nullptr;

/** Publish parsed aircraft to the shared buffer atomically. */
void publish(const Aircraft* src, size_t count)
{
    if (s_mutex != nullptr)
    {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
    }
    for (size_t i = 0; i < count; ++i)
    {
        s_aircraft[i] = src[i];
    }
    s_aircraft_count = count;
    s_last_update_ms = millis();  // base time for dead-reckoning
    if (s_mutex != nullptr)
    {
        xSemaphoreGive(s_mutex);
    }
}

/**
 * ArduinoJson input: reads the response in blocks without holding it all in
 * RAM. esp_http_client_read() handles Transfer-Encoding: chunked itself.
 */
class HttpReader
{
   public:
    HttpReader(esp_http_client_handle_t client, unsigned long deadline)
        : client_(client), deadline_(deadline)
    {
    }

    int read()
    {
        if (pos_ >= len_ && !refill())
        {
            return -1;
        }
        return static_cast<unsigned char>(buffer_[pos_++]);
    }

    size_t readBytes(char* out, size_t length)
    {
        size_t n = 0;
        while (n < length)
        {
            const int c = read();
            if (c < 0)
            {
                break;
            }
            out[n++] = static_cast<char>(c);
        }
        return n;
    }

    size_t bytesRead() const { return total_; }

   private:
    bool refill()
    {
        pos_ = 0;
        len_ = 0;
        if (static_cast<long>(millis() - deadline_) >= 0)
        {
            return false;
        }
        const int n = esp_http_client_read(client_, buffer_, sizeof(buffer_));
        if (n <= 0)
        {
            return false;
        }
        len_ = static_cast<size_t>(n);
        total_ += len_;
        return true;
    }

    esp_http_client_handle_t client_;
    unsigned long deadline_;
    char buffer_[512];
    size_t pos_ = 0;
    size_t len_ = 0;
    size_t total_ = 0;
};

float kmToNauticalMiles(float km) { return km / kKmPerNm; }

bool readJsonFloat(const JsonObject& obj, const char* key, float* out)
{
    if (obj[key].is<float>() || obj[key].is<double>() || obj[key].is<int>())
    {
        *out = obj[key].as<float>();
        return true;
    }
    return false;
}

float pickNoseHeading(const JsonObject& plane)
{
    float v = 0.0f;
    if (readJsonFloat(plane, "true_heading", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "mag_heading", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "track", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "dir", &v))
    {
        return v;
    }
    return 0.0f;
}

float pickTrackHeading(const JsonObject& plane)
{
    float v = 0.0f;
    if (readJsonFloat(plane, "track", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "true_heading", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "mag_heading", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "dir", &v))
    {
        return v;
    }
    return 0.0f;
}

float pickGroundSpeed(const JsonObject& plane)
{
    float v = 0.0f;
    if (readJsonFloat(plane, "gs", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "tas", &v))
    {
        return v;
    }
    if (readJsonFloat(plane, "ias", &v))
    {
        return v;
    }
    return 0.0f;
}

bool isOnGround(const JsonObject& plane)
{
    if (!plane["alt_baro"].is<const char*>())
    {
        return false;
    }
    return strcmp(plane["alt_baro"].as<const char*>(), "ground") == 0;
}

void copyJsonStringTrimmed(const JsonObject& obj,
                           const char* key,
                           char* out,
                           size_t out_len)
{
    out[0] = '\0';
    if (out_len == 0 || !obj[key].is<const char*>())
    {
        return;
    }
    const char* s = obj[key].as<const char*>();
    size_t n = strnlen(s, out_len - 1);
    while (n > 0 && s[n - 1] == ' ')
    {
        --n;
    }
    memcpy(out, s, n);
    out[n] = '\0';
}

void formatAltitudeTag(const JsonObject& plane, char* out, size_t out_len)
{
    out[0] = '\0';
    if (out_len == 0)
    {
        return;
    }

    if (plane["alt_baro"].is<const char*>())
    {
        const char* s = plane["alt_baro"].as<const char*>();
        if (strcmp(s, "ground") == 0)
        {
            strncpy(out, "GND", out_len - 1);
            out[out_len - 1] = '\0';
            return;
        }
    }

    float alt = 0.0f;
    if (readJsonFloat(plane, "alt_baro", &alt) ||
        readJsonFloat(plane, "alt_geom", &alt))
    {
        snprintf(out, out_len, "%d ft", static_cast<int>(lroundf(alt)));
    }
}

void fillTagFields(Aircraft* ac, const JsonObject& plane)
{
    copyJsonStringTrimmed(plane, "flight", ac->callsign, sizeof(ac->callsign));
    if (ac->callsign[0] == '\0')
    {
        copyJsonStringTrimmed(plane, "hex", ac->callsign, sizeof(ac->callsign));
    }

    copyJsonStringTrimmed(plane, "t", ac->type, sizeof(ac->type));
    formatAltitudeTag(plane, ac->alt, sizeof(ac->alt));
}

}  // namespace

void init()
{
    if (s_mutex == nullptr)
    {
        s_mutex = xSemaphoreCreateMutex();
    }
}

size_t aircraftCount() { return s_aircraft_count; }

const Aircraft* aircraftList() { return s_aircraft; }

unsigned long lastUpdateMs() { return s_last_update_ms; }

size_t snapshotAircraft(Aircraft* out,
                        size_t max_out,
                        unsigned long* out_last_update_ms)
{
    if (s_mutex != nullptr)
    {
        xSemaphoreTake(s_mutex, portMAX_DELAY);
    }
    const size_t count =
        s_aircraft_count < max_out ? s_aircraft_count : max_out;
    for (size_t i = 0; i < count; ++i)
    {
        out[i] = s_aircraft[i];
    }
    if (out_last_update_ms != nullptr)
    {
        *out_last_update_ms = s_last_update_ms;
    }
    if (s_mutex != nullptr)
    {
        xSemaphoreGive(s_mutex);
    }
    return count;
}

#if CONFIG_PLANE_RADAR_DEBUG
/** One line per aircraft: callsign, type, altitude, speed, track, distance. */
void logAircraft(const Aircraft* planes,
                 size_t n,
                 double center_lat,
                 double center_lon)
{
    static const char* const kDirs[] =
        {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    const float cos_lat = cosf(static_cast<float>(center_lat) * M_PI / 180.0f);
    for (size_t i = 0; i < n; ++i)
    {
        const Aircraft& a = planes[i];
        const float dx_km =
            (a.lon - static_cast<float>(center_lon)) * 111.32f * cos_lat;
        const float dy_km = (a.lat - static_cast<float>(center_lat)) * 110.57f;
        float bearing = atan2f(dx_km, dy_km) * 180.0f / M_PI;
        if (bearing < 0.0f)
        {
            bearing += 360.0f;
        }
        ESP_LOGI(kTag,
                 "  %-8s %-4s %-10s %4.0f km/h  trk %3.0f  %5.1f km %-2s  "
                 "(%.4f, %.4f)",
                 a.callsign[0] != '\0' ? a.callsign : "?",
                 a.type[0] != '\0' ? a.type : "?",
                 a.alt[0] != '\0' ? a.alt : "?",
                 static_cast<double>(a.gs_knots * 1.852f),
                 static_cast<double>(a.track_deg),
                 static_cast<double>(sqrtf(dx_km * dx_km + dy_km * dy_km)),
                 kDirs[static_cast<int>((bearing + 22.5f) / 45.0f) % 8],
                 static_cast<double>(a.lat),
                 static_cast<double>(a.lon));
    }
}
#endif

bool fetchUpdate(double center_lat, double center_lon, float fetch_radius_km)
{
    const float dist_nm = kmToNauticalMiles(fetch_radius_km);

    char url[160];
    snprintf(url,
             sizeof(url),
             "%s%.6f/lon/%.6f/dist/%.1f",
             kApiBase,
             center_lat,
             center_lon,
             static_cast<double>(dist_nm));

    // Keep only the fields we render; the rest never reaches RAM.
    JsonDocument filter;
    JsonObject f = filter["ac"].add<JsonObject>();
    for (const char* key : {"lat",
                            "lon",
                            "true_heading",
                            "mag_heading",
                            "track",
                            "dir",
                            "gs",
                            "tas",
                            "ias",
                            "alt_baro",
                            "alt_geom",
                            "seen_pos",
                            "flight",
                            "hex",
                            "t",
                            "category"})
    {
        f[key] = true;
    }

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = kRequestTimeoutMs;
    cfg.user_agent = "ESP32-Plane-Radar";
    // Unlike the original (setInsecure), the TLS certificate is verified.
    cfg.crt_bundle_attach = esp_crt_bundle_attach;

    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr)
    {
        ESP_LOGW(kTag, "http client init failed");
        return false;
    }

    const esp_err_t open_err = esp_http_client_open(client, 0);
    if (open_err != ESP_OK || esp_http_client_fetch_headers(client) < 0)
    {
        ESP_LOGW(kTag, "request failed: %s", esp_err_to_name(open_err));
        esp_http_client_cleanup(client);
        return false;
    }
    const int code = esp_http_client_get_status_code(client);
    if (code != 200)
    {
        ESP_LOGW(kTag, "HTTP %d", code);
        esp_http_client_cleanup(client);
        return false;
    }

    HttpReader body(client, millis() + kRequestTimeoutMs);
    JsonDocument doc;
    const DeserializationError err =
        deserializeJson(doc, body, DeserializationOption::Filter(filter));
    esp_http_client_cleanup(client);
    if (err)
    {
        if (body.bytesRead() == 0)
        {
            ESP_LOGW(kTag, "empty response");
        }
        else
        {
            ESP_LOGW(kTag, "JSON parse error: %s", err.c_str());
        }
        return false;
    }

    // Parse into a local buffer, then publish atomically so a reader on another
    // thread never sees a half-updated list.
    static Aircraft parsed[kMaxAircraft];  // only one task calls fetchUpdate
    size_t n = 0;
    JsonArray ac = doc["ac"].as<JsonArray>();
    if (!ac.isNull())
    {
        for (JsonObject plane : ac)
        {
            if (n >= kMaxAircraft)
            {
                break;
            }
            if (!plane["lat"].is<float>() || !plane["lon"].is<float>())
            {
                continue;
            }
            if (isOnGround(plane) && !config::kAdsbShowGroundAircraft)
            {
                continue;
            }

            parsed[n].lat = plane["lat"].as<float>();
            parsed[n].lon = plane["lon"].as<float>();
            parsed[n].nose_deg = pickNoseHeading(plane);
            parsed[n].track_deg = pickTrackHeading(plane);
            parsed[n].gs_knots = pickGroundSpeed(plane);

            // seen_pos: seconds since this position was measured. Use it as the
            // dead-reckoning age offset, capped so a very stale fix isn't flung
            // far.
            float seen_pos = 0.0f;
            readJsonFloat(plane, "seen_pos", &seen_pos);
            if (seen_pos < 0.0f) seen_pos = 0.0f;
            if (seen_pos > 30.0f) seen_pos = 30.0f;
            parsed[n].pos_age_ms = static_cast<uint32_t>(seen_pos * 1000.0f);

            fillTagFields(&parsed[n], plane);
            ++n;
        }
    }

    publish(parsed, n);
    ESP_LOGI(kTag, "%u aircraft", static_cast<unsigned>(n));
#if CONFIG_PLANE_RADAR_DEBUG
    logAircraft(parsed, n, center_lat, center_lon);
#endif
    return true;
}

}  // namespace services::adsb
