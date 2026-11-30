#include <esp_check.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <stdatomic.h>
#include <string.h>

#include "flights_internal.h"
#include "net.h"
#include "settings.h"

static const char* TAG = "flights";

/** adsb.fi public API limit: 1 request/s. */
#define FETCH_PERIOD_US (5000LL * 1000)
#define MIN_FETCH_GAP_US (1100LL * 1000)
#define TASK_STACK 12288  // TLS handshake (same as the C++ adsb task)
#define TASK_PRIORITY 1   // same as the UI: parsing must not starve drawing

static flights_config_t s_config;
static TaskHandle_t s_task;
/** Location or range changed: fetch again as soon as allowed. */
static atomic_bool s_refresh;

/** Aircraft of the last successful fetch, for the UI. */
static SemaphoreHandle_t s_mutex;
static aircraft_t s_aircraft[FLIGHTS_MAX_AIRCRAFT];
static size_t s_count;
static int64_t s_fetched_us;

void flights_wake(void)
{
    if (s_task != NULL)
    {
        xTaskNotifyGive(s_task);
    }
}

size_t flights_snapshot(aircraft_t* out, size_t max_out, int64_t* fetched_us)
{
    *fetched_us = 0;
    if (s_mutex == NULL)
    {
        return 0;
    }
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    const size_t n = s_count < max_out ? s_count : max_out;
    memcpy(out, s_aircraft, n * sizeof(aircraft_t));
    *fetched_us = s_fetched_us;
    xSemaphoreGive(s_mutex);
    return n;
}

static void fetch_aircraft(void)
{
    static aircraft_t parsed[FLIGHTS_MAX_AIRCRAFT];  // fetch task only
    settings_t s;
    settings_get(&s);
    size_t n = 0;
    if (!adsb_fetch(s.lat,
                    s.lon,
                    s_config.radius_km(),
                    parsed,
                    FLIGHTS_MAX_AIRCRAFT,
                    &n))
    {
        return;
    }
    // Published at once: a reader never sees a half-updated list.
    xSemaphoreTake(s_mutex, portMAX_DELAY);
    memcpy(s_aircraft, parsed, n * sizeof(aircraft_t));
    s_count = n;
    s_fetched_us = esp_timer_get_time();  // base time for dead-reckoning
    xSemaphoreGive(s_mutex);
}

/** Rounded up, so the deadline has passed on wake-up. */
static TickType_t ticks_until(int64_t deadline_us)
{
    if (deadline_us == FLIGHTS_NO_DEADLINE)
    {
        return portMAX_DELAY;
    }
    const int64_t left_us = deadline_us - esp_timer_get_time();
    if (left_us <= 0)
    {
        return 0;
    }
    return pdMS_TO_TICKS((left_us + 999) / 1000) + 1;
}

static void fetch_task(void* arg)
{
    (void)arg;
    int64_t next_fetch_us = 0;  // right away
    int64_t last_fetch_us = -MIN_FETCH_GAP_US;
    for (;;)
    {
        // No network: sleep until there is one.
        xEventGroupWaitBits(net_event_group(),
                            NET_CONNECTED_BIT,
                            pdFALSE,
                            pdTRUE,
                            portMAX_DELAY);

        if (atomic_exchange(&s_refresh, false) &&
            last_fetch_us + MIN_FETCH_GAP_US < next_fetch_us)
        {
            next_fetch_us = last_fetch_us + MIN_FETCH_GAP_US;
        }
        if (esp_timer_get_time() >= next_fetch_us)
        {
            fetch_aircraft();
            last_fetch_us = esp_timer_get_time();
            next_fetch_us = last_fetch_us + FETCH_PERIOD_US;
            continue;
        }

        char callsign[9];
        int64_t route_wake_us = FLIGHTS_NO_DEADLINE;
        if (route_next_request(callsign, &route_wake_us))
        {
            route_request(callsign);
            continue;
        }
        // Until the next fetch, a route request or a settings change.
        const int64_t wake_us =
            route_wake_us < next_fetch_us ? route_wake_us : next_fetch_us;
        ulTaskNotifyTake(pdTRUE, ticks_until(wake_us));
    }
}

static void on_settings_changed(void* arg,
                                esp_event_base_t base,
                                int32_t id,
                                void* data)
{
    (void)arg;
    (void)base;
    (void)id;
    const uint32_t fields = *(const uint32_t*)data;
    if (fields & (SETTINGS_FIELD_LOCATION | SETTINGS_FIELD_RANGE))
    {
        atomic_store(&s_refresh, true);
        flights_wake();
    }
}

esp_err_t flights_start(const flights_config_t* config)
{
    ESP_RETURN_ON_FALSE(s_task == NULL, ESP_ERR_INVALID_STATE, TAG, "twice");
    ESP_RETURN_ON_FALSE(config != NULL && config->radius_km != NULL,
                        ESP_ERR_INVALID_ARG,
                        TAG,
                        "radius_km missing");
    ESP_RETURN_ON_FALSE(net_event_group() != NULL,
                        ESP_ERR_INVALID_STATE,
                        TAG,
                        "net_init() first");
    s_config = *config;
    s_mutex = xSemaphoreCreateMutex();
    ESP_RETURN_ON_FALSE(s_mutex, ESP_ERR_NO_MEM, TAG, "no mutex");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(SETTINGS_EVENT,
                                                   SETTINGS_EVENT_CHANGED,
                                                   on_settings_changed,
                                                   NULL),
                        TAG,
                        "register");
    ESP_RETURN_ON_FALSE(xTaskCreate(fetch_task,
                                    "flights",
                                    TASK_STACK,
                                    NULL,
                                    TASK_PRIORITY,
                                    &s_task) == pdPASS,
                        ESP_ERR_NO_MEM,
                        TAG,
                        "no task");
    return ESP_OK;
}
