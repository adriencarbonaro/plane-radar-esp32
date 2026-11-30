#include "portal.h"

#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_wifi.h>

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "captive_dns.h"
#include "settings.h"

ESP_EVENT_DEFINE_BASE(PORTAL_EVENT);

static const char* TAG = "portal";

#define MAX_BODY 1024
#define MAX_NETWORKS 15

static httpd_handle_t s_server;
static atomic_bool s_captive;

static const char HEAD[] =
    "<!DOCTYPE html><html lang=\"en\"><head><meta charset=\"utf-8\">"
    "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
    "<title>Plane Radar</title><style>"
    "body{font-family:sans-serif;max-width:26em;margin:auto;padding:1em}"
    "label{display:block;margin-top:1em}"
    "input:not([type=checkbox]),select,button{width:100%;box-sizing:border-box;"
    "padding:.6em;font-size:1em}button{margin-top:1.5em}"
    "</style></head><body><h1>Plane Radar</h1>";

static void send(httpd_req_t* req, const char* text)
{
    httpd_resp_sendstr_chunk(req, text);
}

/** Sends HTML-escaped text (SSIDs are external data). */
static void send_escaped(httpd_req_t* req, const char* text)
{
    for (; *text != '\0'; ++text)
    {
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
                httpd_resp_send_chunk(req, text, 1);
        }
    }
}

static void send_network_list(httpd_req_t* req)
{
    send(req, "<datalist id=\"nets\">");
    // Blocking scan; fails harmlessly while a connection is in progress.
    if (esp_wifi_scan_start(NULL, true) == ESP_OK)
    {
        static wifi_ap_record_t records[MAX_NETWORKS];  // single httpd task
        uint16_t count = MAX_NETWORKS;
        if (esp_wifi_scan_get_ap_records(&count, records) == ESP_OK)
        {
            for (uint16_t i = 0; i < count; ++i)
            {
                if (records[i].ssid[0] == '\0')
                {
                    continue;
                }
                send(req, "<option value=\"");
                send_escaped(req, (const char*)records[i].ssid);
                send(req, "\">");
            }
        }
    }
    send(req, "</datalist>");
}

static esp_err_t handle_root(httpd_req_t* req)
{
    wifi_config_t conf = {0};
    esp_wifi_get_config(WIFI_IF_STA, &conf);
    char ssid[sizeof(conf.sta.ssid) + 1] = {0};  // 32 chars: no terminator
    memcpy(ssid, conf.sta.ssid, sizeof(conf.sta.ssid));
    settings_t settings;
    settings_get(&settings);

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    send(req, HEAD);
    send(req,
         "<form method=\"post\" action=\"/save\">"
         "<label>Wi-Fi network (2.4 GHz)<input name=\"ssid\" list=\"nets\" "
         "maxlength=\"32\" autocapitalize=\"none\" value=\"");
    send_escaped(req, ssid);
    send(req, "\"></label>");
    send_network_list(req);
    send(req,
         "<label>Password<input name=\"pass\" type=\"password\" "
         "maxlength=\"64\" placeholder=\"leave empty to keep (same "
         "network)\"></label>");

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
    for (uint8_t i = 0; i < SETTINGS_RANGE_COUNT; ++i)
    {
        char label[12];
        settings_range_label(i, settings.use_miles, label, sizeof(label));
        snprintf(buf,
                 sizeof(buf),
                 "<option value=\"%u\"%s>%s</option>",
                 i,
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
    return httpd_resp_sendstr_chunk(req, NULL);
}

static int hex_value(char c)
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
static bool form_field(const char* body,
                       const char* key,
                       char* out,
                       size_t out_len)
{
    out[0] = '\0';
    const size_t key_len = strlen(key);
    for (const char* p = body; p != NULL && *p != '\0';)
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
                    const int hi = hex_value(p[1]);
                    const int lo = hi < 0 ? -1 : hex_value(p[2]);
                    if (lo < 0)
                    {
                        return false;
                    }
                    c = (char)((hi << 4) | lo);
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
        if (p != NULL)
        {
            ++p;
        }
    }
    return true;
}

/** Whole string must be a number; false for "" too. */
static bool parse_double(const char* text, double* out)
{
    char* end = NULL;
    *out = strtod(text, &end);
    return end != text && *end == '\0';
}

static bool parse_index(const char* text, uint8_t* out)
{
    char* end = NULL;
    const unsigned long v = strtoul(text, &end, 10);
    if (end == text || *end != '\0' || v > UINT8_MAX)
    {
        return false;
    }
    *out = (uint8_t)v;
    return true;
}

/** Invalid values keep the current setting. */
static void apply_settings(const char* lat,
                           const char* lon,
                           const char* range,
                           bool miles,
                           bool runways)
{
    settings_t s = {.use_miles = miles, .show_runways = runways};
    uint32_t fields = SETTINGS_FIELD_MILES | SETTINGS_FIELD_RUNWAYS;
    if (parse_double(lat, &s.lat) && parse_double(lon, &s.lon))
    {
        fields |= SETTINGS_FIELD_LOCATION;
    }
    else
    {
        ESP_LOGW(TAG, "invalid lat/lon - keeping previous location");
    }
    if (parse_index(range, &s.range_index))
    {
        fields |= SETTINGS_FIELD_RANGE;
    }
    else
    {
        ESP_LOGW(TAG, "invalid range - keeping current range");
    }
    settings_set(&s, fields);
}

static esp_err_t handle_save(httpd_req_t* req)
{
    if (req->content_len == 0 || req->content_len > MAX_BODY)
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid size");
    }
    char body[MAX_BODY + 1];
    size_t got = 0;
    while (got < req->content_len)
    {
        const int n = httpd_req_recv(req, body + got, req->content_len - got);
        if (n <= 0)
        {
            return ESP_FAIL;
        }
        got += (size_t)n;
    }
    body[got] = '\0';

    portal_credentials_t creds = {0};
    char lat[24];
    char lon[24];
    char miles[2];
    char runways[2];
    char range[4];
    // password: 64 chars max (63 for a WPA2 passphrase, 64 for a hex key).
    if (!form_field(body, "ssid", creds.ssid, sizeof(creds.ssid)) ||
        !form_field(body, "pass", creds.pass, sizeof(creds.pass)) ||
        !form_field(body, "lat", lat, sizeof(lat)) ||
        !form_field(body, "lon", lon, sizeof(lon)) ||
        !form_field(body, "miles", miles, sizeof(miles)) ||
        !form_field(body, "runways", runways, sizeof(runways)) ||
        !form_field(body, "range", range, sizeof(range)))
    {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid form");
    }

    httpd_resp_set_type(req, "text/html; charset=utf-8");
    send(req, HEAD);
    send(req,
         "<p>Settings received. Watch the radar screen: if Wi-Fi fails, "
         "reconnect and try again.</p><p><a href=\"/\">Back</a></p>"
         "</body></html>");
    const esp_err_t res = httpd_resp_sendstr_chunk(req, NULL);

    apply_settings(lat,
                   lon,
                   range,
                   strcmp(miles, "T") == 0,
                   strcmp(runways, "T") == 0);
    if (creds.ssid[0] != '\0')
    {
        const esp_err_t err = esp_event_post(PORTAL_EVENT,
                                             PORTAL_EVENT_CREDENTIALS,
                                             &creds,
                                             sizeof(creds),
                                             pdMS_TO_TICKS(100));
        if (err != ESP_OK)
        {
            ESP_LOGW(TAG, "credentials not posted: %s", esp_err_to_name(err));
        }
    }
    return res;
}

/** Captive mode: phones probe arbitrary URLs, send them to the page. */
static esp_err_t handle_not_found(httpd_req_t* req, httpd_err_code_t err)
{
    (void)err;
    if (!atomic_load(&s_captive))
    {
        return httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Not found");
    }
    httpd_resp_set_status(req, "302 Found");
    httpd_resp_set_hdr(req, "Location", "http://" PORTAL_AP_IP "/");
    return httpd_resp_sendstr(req, "Redirect");
}

esp_err_t portal_start(void)
{
    if (s_server != NULL)
    {
        return ESP_OK;
    }
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size = 6144;
    // Leave sockets free for HTTPS, DNS and mDNS.
    cfg.max_open_sockets = 4;
    cfg.lru_purge_enable = true;
    const esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK)
    {
        ESP_LOGE(TAG, "HTTP server start failed: %s", esp_err_to_name(err));
        s_server = NULL;
        return err;
    }
    const httpd_uri_t root = {
        .uri = "/",
        .method = HTTP_GET,
        .handler = handle_root,
    };
    const httpd_uri_t save = {
        .uri = "/save",
        .method = HTTP_POST,
        .handler = handle_save,
    };
    httpd_register_uri_handler(s_server, &root);
    httpd_register_uri_handler(s_server, &save);
    httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, handle_not_found);
    return ESP_OK;
}

void portal_set_captive(bool captive)
{
    atomic_store(&s_captive, captive);
    if (captive)
    {
        if (captive_dns_start() != ESP_OK)
        {
            ESP_LOGW(TAG, "captive DNS not started: type " PORTAL_AP_IP);
        }
    }
    else
    {
        captive_dns_stop();
    }
}
