#pragma once

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <esp_timer.h>

/** Milliseconds since boot (Arduino millis() equivalent). */
inline unsigned long millis()
{
    return static_cast<unsigned long>(esp_timer_get_time() / 1000);
}

inline void delayMs(uint32_t ms) { vTaskDelay(pdMS_TO_TICKS(ms)); }
