#pragma once

/**
 * BOOT button (active low). Gestures are posted as BUTTON_EVENT on the default
 * event loop; nothing needs to be polled.
 */

#include <esp_err.h>
#include <esp_event.h>

#ifdef __cplusplus
extern "C" {
#endif

ESP_EVENT_DECLARE_BASE(BUTTON_EVENT);

/** No event data. */
typedef enum
{
    /** Short press, posted once a double tap has been ruled out. */
    BUTTON_EVENT_TAP,
    BUTTON_EVENT_DOUBLE_TAP,
    /** Posted while the button is still held (also when held since boot). */
    BUTTON_EVENT_LONG_PRESS,
} button_event_id_t;

/**
 * Configures the GPIO interrupt and starts the button task. Call once, after
 * esp_event_loop_create_default().
 */
esp_err_t button_init(void);

#ifdef __cplusplus
}
#endif
