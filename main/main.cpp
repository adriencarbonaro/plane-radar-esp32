/**
 * Plane Radar — WiFi setup, then radar UI on the round GC9A01 display.
 * ESP-IDF port of https://github.com/MatixYo/ESP32-Plane-Radar (MIT).
 */

#include <esp_log.h>
#include <nvs_flash.h>

#if CONFIG_PLANE_RADAR_DEBUG
#include <esp_heap_caps.h>
#include <esp_system.h>
#endif

#include "config.h"
#include "hardware/display.h"
#include "platform.h"
#include "services/adsb_client.h"
#include "services/boot_button.h"
#include "services/radar_location.h"
#include "services/route_client.h"
#include "services/wifi_setup.h"
#include "ui/plane_view.h"
#include "ui/radar_display.h"
#include "ui/radar_range.h"
#include "ui/status_screens.h"

#include "version.h"

namespace
{

constexpr char kTag[] = "main";

bool g_radar_visible = false;
unsigned long g_wifi_down_since = 0;
unsigned long g_last_reconnect_ms = 0;
unsigned long g_last_redraw_ms = 0;
TaskHandle_t g_adsb_task = nullptr;

#if CONFIG_PLANE_RADAR_DEBUG
/** Memory report: free heap now / lowest ever / largest block (TLS needs a big
 *  contiguous one), and the smallest remaining stack of each task. */
void logDebugStats()
{
    static unsigned long last_ms = 0;
    if (last_ms != 0 &&
        millis() - last_ms < CONFIG_PLANE_RADAR_DEBUG_INTERVAL_S * 1000UL)
    {
        return;
    }
    last_ms = millis();
    ESP_LOGI(
        "debug",
        "heap free %u, min %u, largest block %u | stack left: main %u, "
        "adsb %u",
        static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_8BIT)),
        static_cast<unsigned>(esp_get_minimum_free_heap_size()),
        static_cast<unsigned>(
            heap_caps_get_largest_free_block(MALLOC_CAP_8BIT)),
        static_cast<unsigned>(uxTaskGetStackHighWaterMark(nullptr)),
        g_adsb_task != nullptr
            ? static_cast<unsigned>(uxTaskGetStackHighWaterMark(g_adsb_task))
            : 0U);
}
#endif

void drawCurrentView()
{
    if (ui::radar::planeViewSelected())
    {
        ui::planeViewDraw();
    }
    else
    {
        ui::radarDisplayDraw();
    }
}

void showRadarIfConnected()
{
    if (!wifiIsConnected())
    {
        g_radar_visible = false;
        return;
    }
    drawCurrentView();
    g_radar_visible = true;
}

void onViewToggle()
{
    ui::radar::toggleView();
    ESP_LOGI(kTag,
             "View: %s",
             ui::radar::planeViewSelected() ? "plane" : "radar");
    if (g_radar_visible && wifiIsConnected())
    {
        drawCurrentView();
    }
}

void onRangeTap()
{
    ui::radar::rangeNext();
    char range_label[12];
    ui::radar::formatCurrentRing3Label(range_label, sizeof(range_label));
    ESP_LOGI(kTag,
             "Range: %s (outer ~%.0f km)",
             range_label,
             static_cast<double>(ui::radar::rangeCurrent().outer_km));

    if (g_radar_visible && wifiIsConnected())
    {
        drawCurrentView();
    }
}

void handleBootButton()
{
    bootButtonPollLongPress();
    switch (bootButtonConsumeTap())
    {
        case BootTap::kSingle:
            onRangeTap();
            break;
        case BootTap::kDouble:
            onViewToggle();
            break;
        case BootTap::kNone:
            break;
    }
}

// ADS-B fetch runs on its own task: the HTTPS request blocks for ~1-2 s, and
// keeping it off the main loop lets the radar keep redrawing (dead-reckoned) at
// 4 Hz throughout. The task publishes into the shared aircraft buffer under a
// lock; the render loop reads a snapshot.
void adsbFetchTask(void*)
{
    unsigned long last_fetch_ms = 0;
    bool fetched_once = false;
    for (;;)
    {
        if (wifiIsConnected())
        {
            if (!fetched_once ||
                millis() - last_fetch_ms >= config::kAdsbFetchIntervalMs)
            {
                services::adsb::fetchUpdate(services::location::lat(),
                                            services::location::lon(),
                                            ui::radar::fetchRadiusKm());
                fetched_once = true;
                last_fetch_ms = millis();
            }
            // Route requested by the plane view. Same task, so two TLS sessions
            // never run at once (limited RAM).
            services::route::processPending();
        }
        delayMs(200);
    }
}

void initNvs()
{
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES ||
        err == ESP_ERR_NVS_NEW_VERSION_FOUND)
    {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

void step()
{
#if CONFIG_PLANE_RADAR_DEBUG
    logDebugStats();
#endif
    handleBootButton();
    if (wifiLoop() && g_radar_visible && wifiIsConnected())
    {
        drawCurrentView();  // range, units or runways changed from the web page
    }

    if (!wifiIsConnected())
    {
        if (g_radar_visible)
        {
            ESP_LOGW(kTag, "WiFi lost — will reconnect");
            g_radar_visible = false;
        }

        if (g_wifi_down_since == 0)
        {
            g_wifi_down_since = millis();
        }

        const unsigned long down_ms = millis() - g_wifi_down_since;
        if (down_ms >= config::kWifiDownGraceMs &&
            millis() - g_last_reconnect_ms >= config::kWifiReconnectIntervalMs)
        {
            g_last_reconnect_ms = millis();
            if (wifiReconnect())
            {
                g_wifi_down_since = 0;
                showRadarIfConnected();
            }
        }
    }
    else
    {
        g_wifi_down_since = 0;
        if (!g_radar_visible)
        {
            showRadarIfConnected();
        }
        else if (millis() - g_last_redraw_ms >= config::kRadarRedrawIntervalMs)
        {
            g_last_redraw_ms = millis();
            if (ui::radar::planeViewSelected())
            {
                ui::planeViewDraw();
            }
            else
            {
                ui::radarDisplayRefreshAircraft();
            }
        }
    }
}

}  // namespace

extern "C" void app_main()
{
    ESP_LOGI(kTag, "Plane Radar %s", DESCRIBE);

    initNvs();
    wifiInit();
    bootButtonInit();
    displayInit();
    if (wifiShowsSetupScreenOnBoot())
    {
        statusScreenPortal();
    }
    services::location::init();
    ui::radar::rangeInit();
    services::adsb::init();
    services::route::init();

    if (wifiSetupConnect())
    {
        showRadarIfConnected();
    }

    if (xTaskCreate(adsbFetchTask, "adsb", 12288, nullptr, 1, &g_adsb_task) !=
        pdPASS)
    {
        ESP_LOGE(kTag, "adsb task creation failed");
    }

    for (;;)
    {
        step();
        delayMs(10);
    }
}
