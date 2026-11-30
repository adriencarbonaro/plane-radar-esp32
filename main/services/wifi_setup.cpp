#include "services/wifi_setup.h"

#include <esp_event.h>
#include <esp_log.h>
#include <esp_netif.h>
#include <esp_system.h>
#include <esp_wifi.h>
#include <mdns.h>

#include <atomic>
#include <cstring>

#include "button.h"
#include "config.h"
#include "platform.h"
#include "services/dns_server.h"
#include "services/settings_store.h"
#include "services/web_portal.h"
#include "settings.h"
#include "ui/status_screens.h"

namespace
{

constexpr char kTag[] = "wifi";
/** Separate from the user settings (settings component). */
constexpr char kWifiPrefsNamespace[] = "wifi";
constexpr char kPrefsForcePortalKey[] = "portal";
/** 8.5 dBm (unit: 0.25 dBm). C3 Super Mini boards connect poorly at full power.
 */
constexpr int8_t kTxPowerQuarterDbm = 34;

#if CONFIG_PLANE_RADAR_SETUP_AP
constexpr bool kSetupAp = true;
#else
constexpr bool kSetupAp = false;
#endif

std::atomic<bool> s_has_ip{false};
std::atomic<bool> s_auto_reconnect{false};
/** Long press seen by the event loop; the reset runs in the main task, which
 * owns the display. */
std::atomic<bool> s_reset_requested{false};
esp_netif_t* s_sta_netif = nullptr;

void onEvent(void*, esp_event_base_t base, int32_t id, void* data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED)
    {
        const auto* event = static_cast<wifi_event_sta_disconnected_t*>(data);
        ESP_LOGW(kTag,
                 "disconnected, reason %u, rssi %d",
                 static_cast<unsigned>(event->reason),
                 event->rssi);
        s_has_ip = false;
        if (s_auto_reconnect)
        {
            esp_wifi_connect();
        }
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP)
    {
        s_has_ip = true;
        const auto* event = static_cast<ip_event_got_ip_t*>(data);
        ESP_LOGI(kTag,
                 "IP " IPSTR " - http://%s.local",
                 IP2STR(&event->ip_info.ip),
                 config::kPortalHostname);
    }
    else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP)
    {
        s_has_ip = false;
    }
}

void onLongPress(void*, esp_event_base_t, int32_t, void*)
{
    s_reset_requested = true;
}

/** Resets and reboots if the button was held; checked by every wait loop. */
void handleResetRequest()
{
    if (s_reset_requested.exchange(false))
    {
        ESP_LOGI(kTag, "BOOT held - resetting WiFi");
        wifiResetCredentialsAndReboot();
    }
}

void radioStart(wifi_mode_t mode)
{
    ESP_ERROR_CHECK(esp_wifi_set_mode(mode));
    ESP_ERROR_CHECK(esp_wifi_start());
    esp_wifi_set_max_tx_power(kTxPowerQuarterDbm);
    esp_wifi_set_ps(WIFI_PS_NONE);
}

void radioStop()
{
    s_auto_reconnect = false;
    esp_wifi_disconnect();
    esp_wifi_stop();
    s_has_ip = false;
}

/** Credentials stored by ESP-IDF in its own NVS area. */
wifi_config_t storedConfig()
{
    wifi_config_t conf = {};
    esp_wifi_get_config(WIFI_IF_STA, &conf);
    return conf;
}

bool waitForLinkWithUi(unsigned long attempt_ms)
{
    const unsigned long start = millis();
    while (millis() - start < attempt_ms)
    {
        if (s_has_ip)
        {
            return true;
        }
        handleResetRequest();
        statusScreenConnectingTick();
        delayMs(config::kWifiConnectingFrameMs);
    }
    return s_has_ip;
}

bool connectSavedNetwork()
{
    if (s_has_ip)
    {
        return true;
    }
    const wifi_config_t conf = storedConfig();
    if (conf.sta.ssid[0] == '\0')
    {
        return false;
    }
    // A 32-byte SSID has no terminating zero.
    char ssid[sizeof(conf.sta.ssid) + 1] = {};
    memcpy(ssid, conf.sta.ssid, sizeof(conf.sta.ssid));
    statusScreenConnectingBegin(ssid);

    for (uint8_t attempt = 1; attempt <= config::kWifiConnectAttempts;
         ++attempt)
    {
        if (attempt > 1)
        {
            ESP_LOGI(kTag,
                     "connect retry %u/%u",
                     attempt,
                     config::kWifiConnectAttempts);
        }
        radioStop();
        delayMs(400);
        radioStart(WIFI_MODE_STA);
        s_auto_reconnect = true;
        esp_wifi_connect();
        if (waitForLinkWithUi(config::kWifiConnectAttemptMs))
        {
            return true;
        }
    }
    radioStop();
    return false;
}

/** Saves the location and display options; invalid values are kept as is. */
void applyDisplaySettings(const services::portal::Form& form)
{
    settings_t s = {};
    uint32_t fields = SETTINGS_FIELD_MILES | SETTINGS_FIELD_RUNWAYS;
    s.use_miles = form.miles;
    s.show_runways = form.runways;
    if (form.has_location)
    {
        s.lat = form.lat;
        s.lon = form.lon;
        fields |= SETTINGS_FIELD_LOCATION;
    }
    else
    {
        ESP_LOGW(kTag, "Invalid lat/lon in portal - keeping previous location");
    }
    if (form.has_range)
    {
        s.range_index = form.range_index;
        fields |= SETTINGS_FIELD_RANGE;
    }
    else
    {
        ESP_LOGW(kTag, "Invalid range in portal - keeping current range");
    }
    settings_set(&s, fields);
}

/** true if the form asks for a different network or password. */
bool wantsNewCredentials(const services::portal::Form& form)
{
    if (form.ssid[0] == '\0')
    {
        return false;
    }
    const wifi_config_t conf = storedConfig();
    const bool same_ssid = strncmp(form.ssid,
                                   reinterpret_cast<const char*>(conf.sta.ssid),
                                   sizeof(conf.sta.ssid)) == 0;
    return !same_ssid || form.pass[0] != '\0';
}

bool storeCredentials(const services::portal::Form& form)
{
    wifi_config_t conf = {};
    memcpy(conf.sta.ssid, form.ssid, strnlen(form.ssid, sizeof(conf.sta.ssid)));
    memcpy(conf.sta.password,
           form.pass,
           strnlen(form.pass, sizeof(conf.sta.password)));
    conf.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    conf.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    conf.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;
    const esp_err_t err = esp_wifi_set_config(WIFI_IF_STA, &conf);
    if (err != ESP_OK)
    {
        ESP_LOGW(kTag, "set_config: %s", esp_err_to_name(err));
    }
    return err == ESP_OK;
}

/** Build-time credentials (menuconfig), used only when none are saved. */
void applyBuildTimeCredentials()
{
    if (CONFIG_PLANE_RADAR_WIFI_SSID[0] == '\0' ||
        storedConfig().sta.ssid[0] != '\0')
    {
        return;
    }
    services::portal::Form form = {};
    strlcpy(form.ssid, CONFIG_PLANE_RADAR_WIFI_SSID, sizeof(form.ssid));
    strlcpy(form.pass, CONFIG_PLANE_RADAR_WIFI_PASSWORD, sizeof(form.pass));
    if (storeCredentials(form))
    {
        ESP_LOGI(kTag, "using build-time network %s", form.ssid);
    }
}

/** Blocking captive portal: returns once connected to the chosen network. */
bool runConfigPortal()
{
    radioStop();
    statusScreenPortal();

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    wifi_config_t ap = {};
    strlcpy(reinterpret_cast<char*>(ap.ap.ssid),
            config::kPortalApName,
            sizeof(ap.ap.ssid));
    ap.ap.ssid_len = strlen(config::kPortalApName);
    ap.ap.channel = 1;
    ap.ap.max_connection = 4;
    ap.ap.authmode = WIFI_AUTH_OPEN;
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap));
    radioStart(WIFI_MODE_APSTA);

    services::portal::setCaptive(true);
    services::dns::start();
    ESP_LOGI(kTag,
             "Setup portal: http://%s.local or http://%s",
             config::kPortalHostname,
             config::kPortalIp);

    const unsigned long started = millis();
    bool connected = false;
    while (!connected)
    {
        handleResetRequest();
        if (config::kWifiPortalTimeoutSec > 0 &&
            millis() - started >= config::kWifiPortalTimeoutSec * 1000UL)
        {
            break;
        }
        services::portal::Form form;
        if (!services::portal::takeForm(&form))
        {
            delayMs(10);
            continue;
        }
        applyDisplaySettings(form);
        // In the portal, the already-saved network is retried too.
        if (form.ssid[0] == '\0' ||
            (wantsNewCredentials(form) && !storeCredentials(form)))
        {
            continue;
        }
        delayMs(500);  // let the browser receive the reply
        statusScreenConnectingBegin(form.ssid);
        esp_wifi_scan_stop();
        esp_wifi_connect();
        connected = waitForLinkWithUi(config::kWifiConnectAttemptMs);
        if (!connected)
        {
            esp_wifi_disconnect();
            statusScreenPortal();
        }
    }

    services::dns::stop();
    services::portal::setCaptive(false);
    if (connected)
    {
        esp_wifi_set_mode(WIFI_MODE_STA);  // turn the access point off
    }
    else
    {
        radioStop();
    }
    return connected;
}

}  // namespace

bool wifiIsConnected() { return s_has_ip; }

void wifiInit()
{
    ESP_ERROR_CHECK(esp_netif_init());
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();  // default IP: 192.168.4.1
    ESP_ERROR_CHECK(
        esp_netif_set_hostname(s_sta_netif, config::kPortalHostname));

    const wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT,
                                               ESP_EVENT_ANY_ID,
                                               onEvent,
                                               nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT,
                                               ESP_EVENT_ANY_ID,
                                               onEvent,
                                               nullptr));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_event_handler_register(BUTTON_EVENT,
                                               BUTTON_EVENT_LONG_PRESS,
                                               onLongPress,
                                               nullptr));

    if (mdns_init() == ESP_OK)
    {
        mdns_hostname_set(config::kPortalHostname);
        mdns_service_add(nullptr, "_http", "_tcp", 80, nullptr, 0);
    }
    else
    {
        ESP_LOGW(kTag, "mDNS unavailable");
    }
}

bool wifiShowsSetupScreenOnBoot()
{
    const services::Settings prefs(kWifiPrefsNamespace, true);
    return kSetupAp && prefs.getBool(kPrefsForcePortalKey, false);
}

void wifiResetCredentialsAndReboot()
{
    {
        services::Settings prefs(kWifiPrefsNamespace, false);
        prefs.putBool(kPrefsForcePortalKey, true);
    }
    radioStop();
    esp_wifi_restore();  // erases the credentials
    settings_reset();
    ESP_LOGI(kTag, "WiFi credentials, location, and units cleared");
    statusScreenWifiReset();
    delayMs(800);
    esp_restart();
}

bool wifiReconnect()
{
    ESP_LOGI(kTag, "reconnecting...");
    return connectSavedNetwork();
}

bool wifiLoop()
{
    handleResetRequest();
    services::portal::Form form;
    if (!services::portal::takeForm(&form))
    {
        return false;
    }
    applyDisplaySettings(form);  // redraw: SETTINGS_EVENT_CHANGED
    if (!wantsNewCredentials(form))
    {
        return false;
    }
    delayMs(500);  // let the browser receive the reply
    const wifi_config_t previous = storedConfig();
    radioStop();
    if (storeCredentials(form) && connectSavedNetwork())
    {
        return true;
    }
    // New network unreachable: fall back to the one that worked.
    ESP_LOGW(kTag, "new network failed - restoring previous one");
    radioStop();
    wifi_config_t restore = previous;
    esp_wifi_set_config(WIFI_IF_STA, &restore);
    connectSavedNetwork();
    return true;
}

bool wifiSetupConnect()
{
    services::portal::start();

    bool force_portal = false;
    {
        services::Settings prefs(kWifiPrefsNamespace, false);
        force_portal = prefs.getBool(kPrefsForcePortalKey, false);
        prefs.remove(kPrefsForcePortalKey);
    }

    applyBuildTimeCredentials();
    if ((!force_portal || !kSetupAp) && connectSavedNetwork())
    {
        return true;
    }
    if (!kSetupAp)
    {
        // No access point: the main loop keeps retrying the saved network.
        ESP_LOGW(kTag, "connection failed - will retry");
        statusScreenConnectFailed();
        return false;
    }
    ESP_LOGI(kTag, "opening setup portal");
    if (runConfigPortal())
    {
        s_auto_reconnect = true;
        return true;
    }
    ESP_LOGW(kTag, "connection failed");
    statusScreenConnectFailed();
    return false;
}
