/**
 * Plane Radar — WiFi setup, then radar UI on the round GC9A01 display.
 * ESP-IDF port of https://github.com/MatixYo/ESP32-Plane-Radar (MIT).
 */

#include <esp_event.h>
#include <esp_log.h>
#include <nvs_flash.h>

#include <atomic>
#include <cstring>

#if CONFIG_PLANE_RADAR_DEBUG
#include <esp_heap_caps.h>
#include <esp_system.h>
#endif

#include "button.h"
#include "config.h"
#include "hardware/display.h"
#include "net.h"
#include "platform.h"
#include "portal.h"
#include "services/adsb_client.h"
#include "services/route_client.h"
#include "settings.h"
#include "ui/plane_view.h"
#include "ui/radar_display.h"
#include "ui/radar_range.h"
#include "ui/status_screens.h"

#include "version.h"

namespace
{

constexpr char kTag[] = "main";

/** What the display shows; follows the network state. */
enum class Screen
{
    kNone,
    kConnecting,
    kPortal,
    kFailed,
    kRadar,
    kReset,
};

/** The main task: it owns the display. */
TaskHandle_t g_ui_task = nullptr;
TaskHandle_t g_adsb_task = nullptr;
/** Set from the event loop task when a setting changed; the UI redraws. */
std::atomic<bool> g_settings_changed{false};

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

bool planeViewSelected()
{
    settings_t s;
    settings_get(&s);
    return s.view == SETTINGS_VIEW_PLANE;
}

void drawCurrentView()
{
    if (planeViewSelected())
    {
        ui::planeViewDraw();
    }
    else
    {
        ui::radarDisplayDraw();
    }
}

void wakeUi() { xTaskNotifyGive(g_ui_task); }

void onSettingsChanged(void*, esp_event_base_t, int32_t, void*)
{
    g_settings_changed = true;
    wakeUi();
}

void onNetChanged(void*, esp_event_base_t, int32_t, void*) { wakeUi(); }

// Both taps only change a setting: the redraw follows SETTINGS_EVENT_CHANGED.
void onViewToggle()
{
    settings_t s;
    settings_get(&s);
    s.view = s.view == SETTINGS_VIEW_PLANE ? SETTINGS_VIEW_RADAR
                                           : SETTINGS_VIEW_PLANE;
    settings_set(&s, SETTINGS_FIELD_VIEW);
}

void onRangeTap()
{
    settings_t s;
    settings_get(&s);
    s.range_index =
        static_cast<uint8_t>((s.range_index + 1) % SETTINGS_RANGE_COUNT);
    settings_set(&s, SETTINGS_FIELD_RANGE);
    char range_label[12];
    ui::radar::formatCurrentRing3Label(range_label, sizeof(range_label));
    ESP_LOGI(kTag,
             "Range: %s (outer ~%.0f km)",
             range_label,
             static_cast<double>(ui::radar::rangeCurrent().outer_km));
}

/** Runs on the event loop task: settings and net are safe from any task. */
void onButton(void*, esp_event_base_t, int32_t id, void*)
{
    switch (id)
    {
        case BUTTON_EVENT_TAP:
            onRangeTap();
            break;
        case BUTTON_EVENT_DOUBLE_TAP:
            onViewToggle();
            break;
        case BUTTON_EVENT_LONG_PRESS:
            ESP_LOGI(kTag, "BOOT held - resetting Wi-Fi and settings");
            settings_reset();
            net_reset();  // shows the reset screen, then restarts
            break;
        default:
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
        if (net_is_connected())
        {
            if (!fetched_once ||
                millis() - last_fetch_ms >= config::kAdsbFetchIntervalMs)
            {
                settings_t s;
                settings_get(&s);
                services::adsb::fetchUpdate(s.lat,
                                            s.lon,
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

Screen screenFor(net_state_t state)
{
    switch (state)
    {
        case NET_STATE_CONNECTING:
            return Screen::kConnecting;
        case NET_STATE_CONNECTED:
        case NET_STATE_LOST:  // short grace period: keep the radar
            return Screen::kRadar;
        case NET_STATE_PORTAL:
            return Screen::kPortal;
        case NET_STATE_FAILED:
            return Screen::kFailed;
        case NET_STATE_RESETTING:
            return Screen::kReset;
        case NET_STATE_STARTING:
            break;
    }
    return Screen::kNone;
}

/** Animation period of a screen; static screens wait for an event. */
TickType_t framePeriod(Screen screen)
{
    switch (screen)
    {
        case Screen::kConnecting:
            return pdMS_TO_TICKS(config::kWifiConnectingFrameMs);
        case Screen::kRadar:
            return pdMS_TO_TICKS(config::kRadarRedrawIntervalMs);
        default:
            return portMAX_DELAY;
    }
}

void drawScreen(Screen screen, const net_status_t& status)
{
    switch (screen)
    {
        case Screen::kConnecting:
            statusScreenConnectingBegin(status.ssid);
            break;
        case Screen::kPortal:
            statusScreenPortal();
            break;
        case Screen::kFailed:
            statusScreenConnectFailed();
            break;
        case Screen::kRadar:
            drawCurrentView();
            break;
        case Screen::kReset:
            statusScreenWifiReset();
            break;
        case Screen::kNone:
            break;
    }
}

/** Next frame: spinner step, or aircraft moved along their track. */
void animateScreen(Screen screen)
{
    if (screen == Screen::kConnecting)
    {
        statusScreenConnectingTick();
    }
    else if (screen == Screen::kRadar)
    {
        if (planeViewSelected())
        {
            ui::planeViewDraw();
        }
        else
        {
            ui::radarDisplayRefreshAircraft();
        }
    }
}

/**
 * Display loop of the main task. Sleeps until an event (network state,
 * settings) or the next animation frame of the current screen.
 */
[[noreturn]] void runUi()
{
    Screen screen = Screen::kNone;
    char ssid[sizeof(net_status_t::ssid)] = {};
    for (;;)
    {
        const bool woken = ulTaskNotifyTake(pdTRUE, framePeriod(screen)) > 0;
#if CONFIG_PLANE_RADAR_DEBUG
        logDebugStats();
#endif
        net_status_t status;
        net_get_status(&status);
        const Screen next = screenFor(status.state);
        const bool settings_changed = g_settings_changed.exchange(false);
        if (next != screen ||
            (next == Screen::kConnecting && strcmp(ssid, status.ssid) != 0))
        {
            screen = next;
            strlcpy(ssid, status.ssid, sizeof(ssid));
            drawScreen(screen, status);
        }
        else if (settings_changed && screen == Screen::kRadar)
        {
            drawCurrentView();
        }
        else if (!woken)
        {
            animateScreen(screen);
        }
    }
}

}  // namespace

extern "C" void app_main()
{
    ESP_LOGI(kTag, "Plane Radar %s", DESCRIBE);
    g_ui_task = xTaskGetCurrentTaskHandle();  // before any event handler

    initNvs();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(settings_init());
    ESP_ERROR_CHECK(esp_event_handler_register(SETTINGS_EVENT,
                                               SETTINGS_EVENT_CHANGED,
                                               onSettingsChanged,
                                               nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(BUTTON_EVENT,
                                               ESP_EVENT_ANY_ID,
                                               onButton,
                                               nullptr));
    ESP_ERROR_CHECK(esp_event_handler_register(NET_EVENT,
                                               NET_EVENT_STATE_CHANGED,
                                               onNetChanged,
                                               nullptr));
    ESP_ERROR_CHECK(net_init());
    ESP_ERROR_CHECK(button_init());
    displayInit();
    services::adsb::init();
    services::route::init();
    if (portal_start() != ESP_OK)
    {
        ESP_LOGE(kTag, "settings page unavailable");
    }
    ESP_ERROR_CHECK(net_start());

    if (xTaskCreate(adsbFetchTask, "adsb", 12288, nullptr, 1, &g_adsb_task) !=
        pdPASS)
    {
        ESP_LOGE(kTag, "adsb task creation failed");
    }

    runUi();
}
