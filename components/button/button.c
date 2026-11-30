#include "button.h"

#include <driver/gpio.h>
#include <esp_check.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/task.h>

#include <stdbool.h>
#include <stdint.h>

ESP_EVENT_DEFINE_BASE(BUTTON_EVENT);

static const char* TAG = "button";

#define PIN ((gpio_num_t)CONFIG_PLANE_RADAR_BUTTON_GPIO)
#define TAP_MIN_US ((int64_t)CONFIG_PLANE_RADAR_BUTTON_TAP_MIN_MS * 1000)
#define DOUBLE_TAP_US ((int64_t)CONFIG_PLANE_RADAR_BUTTON_DOUBLE_TAP_MS * 1000)
#define LONG_PRESS_US ((int64_t)CONFIG_PLANE_RADAR_BUTTON_LONG_PRESS_MS * 1000)
#define NO_DEADLINE INT64_MAX

#define EDGE_QUEUE_LEN 8
#define TASK_STACK 3072
#define TASK_PRIORITY 5

typedef struct
{
    bool down;
    int64_t time_us;
} edge_t;

/** Owned by the button task. */
typedef struct
{
    bool pressed;
    int64_t press_us;
    bool long_fired;
    /** A tap was released and may still become a double tap. */
    bool tap_pending;
    int64_t tap_us;  // release time of that tap
} button_state_t;

static QueueHandle_t s_edges;

static bool is_down(void) { return gpio_get_level(PIN) == 0; }

/** Only timestamps the edge; the task does the rest. */
static void on_edge_isr(void* arg)
{
    (void)arg;
    const edge_t edge = {.down = is_down(), .time_us = esp_timer_get_time()};
    BaseType_t woken = pdFALSE;
    // Queue full: the edge is lost, the next one resynchronizes the state.
    xQueueSendFromISR(s_edges, &edge, &woken);
    portYIELD_FROM_ISR(woken);
}

static void post(button_event_id_t id)
{
    static const char* const names[] = {"tap", "double tap", "long press"};
    ESP_LOGI(TAG, "%s", names[id]);
    const esp_err_t err =
        esp_event_post(BUTTON_EVENT, id, NULL, 0, pdMS_TO_TICKS(100));
    if (err != ESP_OK)
    {
        ESP_LOGW(TAG, "event not posted: %s", esp_err_to_name(err));
    }
}

/** When the task must wake up without an edge (NO_DEADLINE: never). */
static int64_t next_deadline(const button_state_t* st)
{
    if (st->pressed && !st->long_fired)
    {
        return st->press_us + LONG_PRESS_US;
    }
    if (!st->pressed && st->tap_pending)
    {
        return st->tap_us + DOUBLE_TAP_US;
    }
    return NO_DEADLINE;
}

static void on_deadline(button_state_t* st, int64_t now_us)
{
    if (st->pressed && !st->long_fired &&
        now_us - st->press_us >= LONG_PRESS_US)
    {
        st->long_fired = true;
        st->tap_pending = false;
        post(BUTTON_EVENT_LONG_PRESS);
    }
    else if (!st->pressed && st->tap_pending &&
             now_us - st->tap_us >= DOUBLE_TAP_US)
    {
        st->tap_pending = false;
        post(BUTTON_EVENT_TAP);
    }
}

static void on_edge(button_state_t* st, const edge_t* edge)
{
    if (edge->down == st->pressed)
    {
        return;  // bounce, or an edge lost when the queue was full
    }
    if (edge->down)
    {
        st->pressed = true;
        st->press_us = edge->time_us;
        st->long_fired = false;
        return;
    }

    // A late wake-up must not turn a long press into a tap.
    on_deadline(st, edge->time_us);
    st->pressed = false;
    if (st->long_fired || edge->time_us - st->press_us < TAP_MIN_US)
    {
        return;
    }
    if (st->tap_pending && edge->time_us - st->tap_us <= DOUBLE_TAP_US)
    {
        st->tap_pending = false;
        post(BUTTON_EVENT_DOUBLE_TAP);
        return;
    }
    if (st->tap_pending)
    {
        // The first tap's window ran out while the second one was held.
        post(BUTTON_EVENT_TAP);
    }
    st->tap_pending = true;
    st->tap_us = edge->time_us;
}

/** Rounded up, so the deadline has passed on wake-up. */
static TickType_t ticks_until(int64_t deadline_us)
{
    if (deadline_us == NO_DEADLINE)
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

static void button_task(void* arg)
{
    (void)arg;
    button_state_t st = {0};
    for (;;)
    {
        edge_t edge;
        if (xQueueReceive(s_edges, &edge, ticks_until(next_deadline(&st))) ==
            pdTRUE)
        {
            on_edge(&st, &edge);
        }
        else
        {
            on_deadline(&st, esp_timer_get_time());
        }
    }
}

esp_err_t button_init(void)
{
    ESP_RETURN_ON_FALSE(s_edges == NULL, ESP_ERR_INVALID_STATE, TAG, "twice");
    s_edges = xQueueCreate(EDGE_QUEUE_LEN, sizeof(edge_t));
    ESP_RETURN_ON_FALSE(s_edges, ESP_ERR_NO_MEM, TAG, "no queue");

    const gpio_config_t io = {
        .pin_bit_mask = 1ULL << PIN,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .intr_type = GPIO_INTR_ANYEDGE,
    };
    ESP_RETURN_ON_ERROR(gpio_config(&io), TAG, "gpio_config");
    const esp_err_t err = gpio_install_isr_service(0);
    ESP_RETURN_ON_FALSE(err == ESP_OK || err == ESP_ERR_INVALID_STATE,
                        err,
                        TAG,
                        "isr service");

    ESP_RETURN_ON_FALSE(xTaskCreate(button_task,
                                    "button",
                                    TASK_STACK,
                                    NULL,
                                    TASK_PRIORITY,
                                    NULL) == pdPASS,
                        ESP_ERR_NO_MEM,
                        TAG,
                        "no task");
    // Held since boot: no edge will come, queue the press so a long press
    // still counts. Before the interrupt, so the edges stay in order.
    if (is_down())
    {
        const edge_t press = {.down = true, .time_us = esp_timer_get_time()};
        xQueueSend(s_edges, &press, 0);
    }
    ESP_RETURN_ON_ERROR(gpio_isr_handler_add(PIN, on_edge_isr, NULL),
                        TAG,
                        "isr handler");
    return ESP_OK;
}
