#include "services/route_client.h"

#include <ArduinoJson.h>
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

#include <cctype>
#include <cstdio>
#include <cstring>

#include "platform.h"
#include "services/text_ascii.h"

namespace services::route
{
namespace
{

constexpr char kTag[] = "route";
constexpr char kApiBase[] = "https://api.adsbdb.com/v0/callsign/";
constexpr int kTimeoutMs = 5000;
constexpr size_t kCacheSize = 12;
constexpr size_t kMaxBody = 3072;
constexpr unsigned long kRetryAfterErrorMs = 30000;
/** Routes change from day to day: limited lifetime. */
constexpr unsigned long kTtlMs = 60UL * 60UL * 1000UL;

struct Entry
{
    char callsign[9];
    Route route;
    unsigned long stored_ms;
};

Entry s_cache[kCacheSize];
size_t s_next_slot = 0;
char s_pending[9];
unsigned long s_error_ms = 0;
bool s_had_error = false;
SemaphoreHandle_t s_mutex = nullptr;

struct Lock
{
    Lock() { xSemaphoreTake(s_mutex, portMAX_DELAY); }
    ~Lock() { xSemaphoreGive(s_mutex); }
};

Entry* find(const char* callsign)
{
    for (Entry& e : s_cache)
    {
        if (e.callsign[0] != '\0' && strcmp(e.callsign, callsign) == 0)
        {
            return &e;
        }
    }
    return nullptr;
}

/** The callsign comes from the network and ends up in a URL: alphanumerics
 * only. */
bool isValidCallsign(const char* s)
{
    size_t n = 0;
    for (; s[n] != '\0'; ++n)
    {
        if (!isalnum(static_cast<unsigned char>(s[n])))
        {
            return false;
        }
    }
    return n >= 3 && n <= 8;
}

bool readAirport(JsonObjectConst obj, Airport* out)
{
    const char* code = obj["iata_code"] | "";
    if (code[0] == '\0')
    {
        code = obj["icao_code"] | "";
    }
    text::toAscii(code, out->code, sizeof(out->code));
    text::toAscii(obj["municipality"] | "", out->city, sizeof(out->city));
    return out->code[0] != '\0';
}

/** true if the answer is usable (found or unknown); false = retry. */
bool request(const char* callsign, Route* out)
{
    char url[96];
    snprintf(url, sizeof(url), "%s%s", kApiBase, callsign);

    esp_http_client_config_t cfg = {};
    cfg.url = url;
    cfg.timeout_ms = kTimeoutMs;
    cfg.user_agent = "ESP32-Plane-Radar";
    cfg.crt_bundle_attach = esp_crt_bundle_attach;
    esp_http_client_handle_t client = esp_http_client_init(&cfg);
    if (client == nullptr)
    {
        return false;
    }

    static char body[kMaxBody];  // only one task calls request()
    int code = 0;
    int len = -1;
    if (esp_http_client_open(client, 0) == ESP_OK &&
        esp_http_client_fetch_headers(client) >= 0)
    {
        code = esp_http_client_get_status_code(client);
        len = esp_http_client_read_response(client, body, sizeof(body) - 1);
    }
    esp_http_client_cleanup(client);

    if (code == 404)
    {
        out->status = Status::kUnknown;
        return true;
    }
    if (code != 200 || len <= 0)
    {
        ESP_LOGW(kTag, "%s: HTTP %d", callsign, code);
        return false;
    }

    JsonDocument doc;
    const DeserializationError err =
        deserializeJson(doc, body, static_cast<size_t>(len));
    if (err)
    {
        ESP_LOGW(kTag, "%s: JSON %s", callsign, err.c_str());
        return false;
    }
    const JsonObjectConst route = doc["response"]["flightroute"];
    text::toAscii(route["airline"]["name"] | "",
                  out->airline,
                  sizeof(out->airline));
    const bool ok = readAirport(route["origin"], &out->origin) &&
                    readAirport(route["destination"], &out->destination);
    out->status = ok ? Status::kFound : Status::kUnknown;
    return true;
}

}  // namespace

void init()
{
    s_mutex = xSemaphoreCreateMutex();
    configASSERT(s_mutex);
}

Route lookup(const char* callsign)
{
    Route result = {};
    result.status = Status::kUnknown;
    if (!isValidCallsign(callsign))
    {
        return result;
    }
    const Lock lock;
    const Entry* e = find(callsign);
    if (e != nullptr)
    {
        result = e->route;
        if (millis() - e->stored_ms < kTtlMs)
        {
            return result;
        }
    }
    else
    {
        result.status = Status::kPending;
    }
    strlcpy(s_pending, callsign, sizeof(s_pending));
    return result;
}

void processPending()
{
    char callsign[sizeof(s_pending)];
    {
        const Lock lock;
        if (s_pending[0] == '\0' ||
            (s_had_error && millis() - s_error_ms < kRetryAfterErrorMs))
        {
            return;
        }
        strlcpy(callsign, s_pending, sizeof(callsign));
        s_pending[0] = '\0';
    }

    Route route = {};
    const bool ok = request(callsign, &route);

    const Lock lock;
    s_had_error = !ok;
    if (!ok)
    {
        s_error_ms = millis();  // lookup() will queue the callsign again
        return;
    }
    Entry* e = find(callsign);
    if (e == nullptr)
    {
        e = &s_cache[s_next_slot];
        s_next_slot = (s_next_slot + 1) % kCacheSize;
    }
    strlcpy(e->callsign, callsign, sizeof(e->callsign));
    e->route = route;
    e->stored_ms = millis();
    ESP_LOGI(kTag,
             "%s: %s > %s",
             callsign,
             route.status == Status::kFound ? route.origin.code : "?",
             route.status == Status::kFound ? route.destination.code : "?");
}

}  // namespace services::route
