#include "ui.h"

#include <esp_check.h>
#include <esp_event.h>
#include <esp_log.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <string.h>

#include "display.h"
#include "net.h"
#include "ui_internal.h"

static const char* TAG = "ui";

#define TASK_STACK 8192
#define TASK_PRIORITY 1
#define QUEUE_LEN 8

typedef enum
{
    MSG_NET,       // network state changed: read net_get_status()
    MSG_SETTINGS,  // fields: settings_field_t mask
} msg_type_t;

typedef struct
{
    msg_type_t type;
    uint32_t fields;
} ui_msg_t;

typedef enum
{
    SCREEN_NONE,
    SCREEN_CONNECTING,
    SCREEN_PORTAL,
    SCREEN_FAILED,
    SCREEN_RADAR,
    SCREEN_PLANE,
    SCREEN_RESET,
} screen_t;

static QueueHandle_t s_queue;
/** Owned by the UI task. */
static screen_t s_screen = SCREEN_NONE;
static char s_ssid[33];
static lv_obj_t* s_screen_obj;

static screen_t screen_for(const net_status_t* net, const settings_t* s)
{
    switch (net->state)
    {
        case NET_STATE_CONNECTING:
            return SCREEN_CONNECTING;
        case NET_STATE_CONNECTED:
        case NET_STATE_LOST:  // short grace period: keep the radar
            return s->view == SETTINGS_VIEW_PLANE ? SCREEN_PLANE : SCREEN_RADAR;
        case NET_STATE_PORTAL:
            return SCREEN_PORTAL;
        case NET_STATE_FAILED:
            return SCREEN_FAILED;
        case NET_STATE_RESETTING:
            return SCREEN_RESET;
        case NET_STATE_STARTING:
            break;
    }
    return SCREEN_NONE;
}

static lv_obj_t* create_screen(screen_t screen, const net_status_t* net)
{
    switch (screen)
    {
        case SCREEN_CONNECTING:
            return status_connecting_create(net->ssid);
        case SCREEN_PORTAL:
            return status_portal_create();
        case SCREEN_FAILED:
            return status_failed_create();
        case SCREEN_RADAR:
            return radar_view_create();
        case SCREEN_PLANE:
            return plane_view_create();
        case SCREEN_RESET:
            return status_reset_create();
        case SCREEN_NONE:
            break;
    }
    return blank_screen_create();
}

/**
 * Shows the screen matching the network state and the settings; `force`
 * replaces it even when unchanged.
 */
static void update_screen(bool force)
{
    net_status_t net;
    net_get_status(&net);
    settings_t s;
    settings_get(&s);
    const screen_t next = screen_for(&net, &s);
    if (!force && next == s_screen &&
        (next != SCREEN_CONNECTING || strcmp(s_ssid, net.ssid) == 0))
    {
        return;
    }
    s_screen = next;
    strlcpy(s_ssid, net.ssid, sizeof(s_ssid));
    s_screen_obj = create_screen(next, &net);
    // The previous screen and its timers are deleted.
    lv_screen_load_anim(s_screen_obj, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, true);
}

static void handle(const ui_msg_t* msg)
{
    if (msg->type == MSG_SETTINGS && !(msg->fields & SETTINGS_FIELD_VIEW) &&
        (s_screen == SCREEN_RADAR || s_screen == SCREEN_PLANE))
    {
        view_refresh(s_screen_obj);  // range, units, runways or location
        return;
    }
    update_screen(false);
}

static void ui_task(void* arg)
{
    (void)arg;
    lv_display_t* display = NULL;
    if (display_init(&display) != ESP_OK)
    {
        ESP_LOGE(TAG, "display unavailable");
        vTaskDelete(NULL);
        return;
    }
    update_screen(true);  // replaces LVGL's default (white) screen
    for (;;)
    {
        // Runs the LVGL timers (animations, view refresh) and draws.
        const uint32_t idle_ms = lv_timer_handler();
        const TickType_t wait = idle_ms == LV_NO_TIMER_READY
                                    ? portMAX_DELAY
                                    : pdMS_TO_TICKS(idle_ms);
        ui_msg_t msg;
        if (xQueueReceive(s_queue, &msg, wait) == pdTRUE)
        {
            do
            {
                handle(&msg);
            } while (xQueueReceive(s_queue, &msg, 0) == pdTRUE);
        }
    }
}

/** Runs on the event loop task: forwards to the UI task. */
static void on_event(void* arg, esp_event_base_t base, int32_t id, void* data)
{
    (void)arg;
    (void)id;
    ui_msg_t msg = {.type = MSG_NET};
    if (base == SETTINGS_EVENT)
    {
        msg.type = MSG_SETTINGS;
        msg.fields = *(const uint32_t*)data;
    }
    if (xQueueSend(s_queue, &msg, 0) != pdTRUE)
    {
        ESP_LOGW(TAG, "event dropped");
    }
}

esp_err_t ui_start(void)
{
    ESP_RETURN_ON_FALSE(s_queue == NULL, ESP_ERR_INVALID_STATE, TAG, "twice");
    s_queue = xQueueCreate(QUEUE_LEN, sizeof(ui_msg_t));
    ESP_RETURN_ON_FALSE(s_queue, ESP_ERR_NO_MEM, TAG, "no queue");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(NET_EVENT,
                                                   NET_EVENT_STATE_CHANGED,
                                                   on_event,
                                                   NULL),
                        TAG,
                        "register");
    ESP_RETURN_ON_ERROR(esp_event_handler_register(SETTINGS_EVENT,
                                                   SETTINGS_EVENT_CHANGED,
                                                   on_event,
                                                   NULL),
                        TAG,
                        "register");
    ESP_RETURN_ON_FALSE(
        xTaskCreate(ui_task, "ui", TASK_STACK, NULL, TASK_PRIORITY, NULL) ==
            pdPASS,
        ESP_ERR_NO_MEM,
        TAG,
        "no task");
    return ESP_OK;
}
