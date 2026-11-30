#include "services/web_portal.h"

#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "config.h"
#include "settings.h"
#include "ui/radar_range.h"

namespace services::portal
{
namespace
{

constexpr char kTag[] = "portal";
constexpr size_t kMaxBody = 1024;
constexpr uint16_t kMaxNetworks = 15;

httpd_handle_t s_server = nullptr;
QueueHandle_t s_forms = nullptr;
std::atomic<bool> s_captive{false};

constexpr char kHead[] =
    "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Plane Radar</title><style>"
    "body{font-family:sans-serif;max-width:26em;margin:auto;padding:1em}"
    "label{display:block;margin-top:1em}"
    "input:not([type=checkbox]),select,button{width:100%;box-sizing:border-box;"
    "padding:.6em;font-size:1em}button{margin-top:1.5em}"
    "</style></head><body><h1>Plane Radar</h1>";

void send(httpd_req_t* req, const char* text)
{
    httpd_resp_sendstr_chunk(req, text);
}

/** Sends HTML-escaped text (SSIDs are external data). */
void sendEscaped(httpd_req_t* req, const char* text)
{
    for (; *text != '\0'; ++text)
    {
        const char one[2] = {*text, '\0'};
        switch (*text)
        {
            case '&':
                send(req, "&amp;");
                break;
            case '<':
                send(req, "&lt;");
                break;
            case '>':
                send(req, "&gt;");
                break;
            case '"':
                send(req, "&quot;");
                break;
            case '\'':
                send(req, "&#39;");
                break;
            default:
                httpd_resp_send_chunk(req, one, 1);
        }
    }
}

void sendNetworkList(httpd_req_t* req)
{
    send(req, "<datalist id=\"nets\">");
    // Blocking scan; fails harmlessly while a connection is in progress.
    if (esp_wifi_scan_start(nullptr, true) == ESP_OK)
    {
        static wifi_ap_record_t records[kMaxNetworks];  // single httpd task
        uint16_t count = kMaxNetworks;
        if (esp_wifi_scan_get_ap_records(&count, records) == ESP_OK)
        {
            for (uint16_t i = 0; i < count; ++i)
            {
                if (records[i].ssid[0] == '\0')
                {
                    continue;
                }
                send(req, "<option value=\"");
                sendEscaped(req,
                            reinterpret_cast<const char*>(records[i].ssid));
                send(req, "\">");
            }
        }
    }
    send(req, "</datalist>");
}

esp_err_t handleRoot(httpd_req_t* req)
{
    wifi_config_t conf = {};
    esp_wifi_get_config(WIFI_IF_STA, &conf);
    char ssid[sizeof(conf.sta.ssid) + 1] = {};
    memcpy(ssid, conf.sta.ssid, sizeof(conf.sta.ssid));

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    send(req, kHead);
    send(req,
         "<form method=\"post\" action=\"/save\">"
         "<label>Wi-Fi network (2.4 GHz)<input name=\"ssid\" list=\"nets\" "
         "maxlength=\"32\" autocapitalize=\"none\" value=\"");
    sendEscaped(req, ssid);
    send(req, "\"></label>");
    sendNetworkList(req);
    send(req,
         "<label>Password<input name=\"pass\" type=\"password\" "
         "maxlength=\"64\" placeholder=\"leave empty to keep (same "
         "network)\"></label>");

    settings_t settings;
    settings_get(&settings);
    char buf[160];
    snprintf(buf,
             sizeof(buf),
             "<label>Latitude<input name=\"lat\" type=\"number\" step=\"any\" "
             "value=\"%.6f\"></label>",
             settings.lat);
    send(req, buf);
    snprintf(buf,
             sizeof(buf),
             "<label>Longitude<input name=\"lon\" type=\"number\" step=\"any\" "
             "value=\"%.6f\"></label>",
             settings.lon);
    send(req, buf);
    send(req,
         "<label>Radar range (distance of the outer labelled ring)"
         "<select name=\"range\">");
    for (size_t i = 0; i < ui::radar::kRangePresetCount; ++i)
    {
        char label[12];
        ui::radar::formatRing3Label(label,
                                    sizeof(label),
                                    ui::radar::kRangePresets[i].ring3_km,
                                    settings.use_miles);
        snprintf(buf,
                 sizeof(buf),
                 "<option value=\"%u\"%s>%s</option>",
                 static_cast<unsigned>(i),
                 i == settings.range_index ? " selected" : "",
                 label);
        send(req, buf);
    }
    send(req, "</select></label>");
    snprintf(buf,
             sizeof(buf),
             "<label><input type=\"checkbox\" name=\"miles\" value=\"T\"%s> "
             "Distances in miles</label>",
             settings.use_miles ? " checked" : "");
    send(req, buf);
    snprintf(buf,
             sizeof(buf),
             "<label><input type=\"checkbox\" name=\"runways\" value=\"T\"%s> "
             "Show airport runways</label>",
             settings.show_runways ? " checked" : "");
    send(req, buf);
    send(req, "<button type=\"submit\">Save</button></form></body></html>");
    return httpd_resp_sendstr_chunk(req, nullptr);
}

int hexValue(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

/**
 * Extracts and decodes an x-www-form-urlencoded field.
 * Returns false if the value is too long or badly encoded. Missing = "".
 */
bool formField(const char* body, const char* key, char* out, size_t out_len)
{
    out[0] = '\0';
    const size_t key_len = strlen(key);
    for (const char* p = body; p != nullptr && *p != '\0';)
    {
        if (strncmp(p, key, key_len) == 0 && p[key_len] == '=')
        {
            size_t n = 0;
            for (p += key_len + 1; *p != '\0' && *p != '&'; ++p)
            {
                char c = *p;
                if (c == '+')
                {
                    c = ' ';
                }
                else if (c == '%')
                {
                    const int hi = hexValue(p[1]);
                    const int lo = hi < 0 ? -1 : hexValue(p[2]);
                    if (lo < 0)
                    {
                        return false;
                    }
                    c = static_cast<char>((hi << 4) | lo);
                    p += 2;
                }
                if (n + 1 >= out_len)
                {
                    return false;
                }
                out[n++] = c;
            }
            out[n] = '\0';
            return true;
        }
        p = strchr(p, '&');
        if (p != nullptr)
        {
            ++p;
        }
    }
    return true;
}

/** Whole string must be a number; false for "" too. */
bool parseDouble(const char* text, double* out)
{
    char* end = nullptr;
    *out = strtod(text, &end);
    return end != text && *end == '\0';
}

bool parseIndex(const char* text, uint8_t* out)
{
    char* end = nullptr;
    const unsigned long v = strtoul(text, &end, 10);
    if (end == text || *end != '\0' || v > UINT8_MAX)
    {
        return false;
    }
    *out = static_cast<uint8_t>(v);
    return true;
}

esp_err_t handleSave(httpd_req_t* req)
{
    if (req->content_len == 0 || req->content_len > kMaxBody)
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid size");
    }
    char body[kMaxBody + 1];
    size_t got = 0;
    while (got < req->content_len)
    {
        const int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0)
        {
            return ESP_FAIL;
        }
        got += n;
    }
    body[got] = '\0';

    Form form = {};
    char lat[24];
    char lon[24];
    char miles[2];
    char runways[2];
    char range[4];
    // password: 64 chars max (63 for a WPA2 passphrase, 64 for a hex key).
    if (!formField(body, "ssid", form.ssid, sizeof(form.ssid)) ||
        !formField(body, "pass", form.pass, sizeof(form.pass)) ||
        !formField(body, "lat", lat, sizeof(lat)) ||
        !formField(body, "lon", lon, sizeof(lon)) ||
        !formField(body, "miles", miles, sizeof(miles)) ||
        !formField(body, "runways", runways, sizeof(runways)) ||
        !formField(body, "range", range, sizeof(range)))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form");
    }
    form.has_location =
        parseDouble(lat, &form.lat) && parseDouble(lon, &form.lon);
    form.miles = strcmp(miles, "T") == 0;
    form.runways = strcmp(runways, "T") == 0;
    form.has_range = parseIndex(range, &form.range_index);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    send(req, kHead);
    send(req,
         "<p>Settings received. Watch the radar screen: if Wi-Fi fails, "
         "reconnect and try again.</p><p><a href=\"/\">Back</a></p>"
         "</body></html>");
    const esp_err_t res = httpd_resp_sendstr_chunk(req, nullptr);
    xQueueOverwrite(s_forms, &form);
    return res;
}

/** Phones probe arbitrary URLs: redirect them to the portal. */
esp_err_t handleNotFound(httpd_req_t* req, httpd_err_code_t)
{
    if (!s_captive)
    {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    }
    char location[40];
    snprintf(location, sizeof(location), "http://%s/", config::kPortalIp);
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", location);
    return httpd_resp_sendstr(req, "Redirect");
}

}  // namespace

bool start()
{
    if (s_server != nullptr)
    {
        return true;
    }
    if (s_forms == nullptr)
    {
        s_forms = xQueueCreate(1, sizeof(Form));
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    // Leave sockets free for HTTPS, DNS and mDNS.
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;
    if (s_forms == nullptr || httpd_start(&s_server, &cfg) != ESP_OK)
    {
        ESP_LOGE(kTag, "HTTP server start failed");
        s_server = nullptr;
        return false;
    }
    httpd_uri_t root = {};
    root.uri = "/";
    root.method = HTTP_GET;
    root.handler = handleRoot;
    httpd_register_uri_handler(s_server, &root);
    httpd_uri_t save = {};
    save.uri = "/save";
    save.method = HTTP_POST;
    save.handler = handleSave;
    httpd_register_uri_handler(s_server, &save);
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, handleNotFound);
    return true;
}

void setCaptive(bool captive) { s_captive = captive; }

bool takeForm(Form* out)
{
    return s_forms != nullptr && xQueueReceive(s_forms, out, 0) == pdTRUE;
}

}  // namespace services::portal
