/**
 * Plane Radar: aircraft around a location, on a round GC9A01 display.
 * ESP-IDF port of https://github.com/MatixYo/ESP32-Plane-Radar (MIT).
 *
 * Starts the components; each one runs on its own task or timers and they
 * talk through events. The button handler below maps gestures to settings.
 */

#include <esp_event.h>
#include <esp_log.h>
#include <nvs_flash.h>

#if CONFIG_PLANE_RADAR_DEBUG
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#endif

#include "button.h"
#include "flights.h"
#include "net.h"
#include "portal.h"
#include "settings.h"
#include "ui.h"
#include "version.h"

static const char* TAG = "main";

#if CONFIG_PLANE_RADAR_DEBUG
/** Smallest remaining stack of a task (bytes), 0 if there is no such task. */
static unsigned stack_left(const char* task)
{
    TaskHandle_t handle = xTaskGetHandle(task);
    return handle != NULL ? (unsigned)uxTaskGetStackHighWaterMark(handle) : 0U;
}

/** Memory report: free heap now / lowest ever / largest block (TLS needs a big
 *  contiguous one), and the smallest remaining stack of the app's tasks. */
static void log_debug_stats(void* arg)
{
    (void)arg;
    ESP_LOGI("debug",
             "heap free %u, min %u, largest block %u | stack left: ui %u, "
             "flights %u, net %u, button %u",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_8BIT),
             (unsigned)esp_get_minimum_free_heap_size(),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_8BIT),
             stack_left("ui"),
             stack_left("flights"),
             stack_left("net"),
             stack_left("button"));
}

static void start_debug_stats(void)
{
    const esp_timer_create_args_t args = {
        .callback = log_debug_stats,
        .dispatch_method = ESP_TIMER_TASK,
        .name = "debug",
        .skip_unhandled_events = true,
    };
    esp_timer_handle_t timer = NULL;
    ESP_ERROR_CHECK(esp_timer_create(&args, &timer));
    ESP_ERROR_CHECK(esp_timer_start_periodic(
        timer,
        CONFIG_PLANE_RADAR_DEBUG_INTERVAL_S * 1000000ULL));
}
#endif

/**
 * Tap: next range. Double tap: radar / nearest aircraft. Long press: Wi-Fi and
 * settings reset. Runs on the event loop task; the screen follows the settings
 * events.
 */
static void on_button(void* arg, esp_event_base_t base, int32_t id, void* data)
{
    (void)arg;
    (void)base;
    (void)data;
    settings_t s;
    settings_get(&s);
    switch (id)
    {
        case BUTTON_EVENT_TAP:
        {
            s.range_index =
                (uint8_t)((s.range_index + 1) % SETTINGS_RANGE_COUNT);
            settings_set(&s, SETTINGS_FIELD_RANGE);
            char label[12];
            settings_range_label(s.range_index,
                                 s.use_miles,
                                 label,
                                 sizeof(label));
            ESP_LOGI(TAG, "Range: %s", label);
            break;
        }
        case BUTTON_EVENT_DOUBLE_TAP:
            s.view = s.view == SETTINGS_VIEW_PLANE ? SETTINGS_VIEW_RADAR
                                                   : SETTINGS_VIEW_PLANE;
            settings_set(&s, SETTINGS_FIELD_VIEW);
            break;
        case BUTTON_EVENT_LONG_PRESS:
            ESP_LOGI(TAG, "BOOT held - resetting Wi-Fi and settings");
            settings_reset();
            net_reset();  // shows the reset screen, then restarts
            break;
        default:
            break;
    }
}

static void init_nvs(void)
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

void app_main(void)
{
    ESP_LOGI(TAG, "Plane Radar %s", DESCRIBE);

    init_nvs();
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    ESP_ERROR_CHECK(settings_init());
    ESP_ERROR_CHECK(esp_event_handler_register(BUTTON_EVENT,
                                               ESP_EVENT_ANY_ID,
                                               on_button,
                                               NULL));
    ESP_ERROR_CHECK(net_init());
    ESP_ERROR_CHECK(button_init());
    ESP_ERROR_CHECK(ui_start());
    if (portal_start() != ESP_OK)
    {
        ESP_LOGE(TAG, "settings page unavailable");
    }
    const flights_config_t flights = {.radius_km = ui_fetch_radius_km};
    ESP_ERROR_CHECK(flights_start(&flights));
    ESP_ERROR_CHECK(net_start());
#if CONFIG_PLANE_RADAR_DEBUG
    start_debug_stats();
#endif
    // Everything runs on its own task from here: app_main returns.
}
