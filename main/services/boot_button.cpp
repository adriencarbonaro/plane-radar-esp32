#include "services/boot_button.h"

#include <driver/gpio.h>
#include <esp_attr.h>
#include <esp_log.h>

#include "config.h"
#include "platform.h"
#include "services/wifi_setup.h"

namespace
{

portMUX_TYPE s_mux = portMUX_INITIALIZER_UNLOCKED;
volatile bool s_tap_pending = false;
volatile bool s_double_pending = false;
volatile unsigned long s_tap_ms = 0;
volatile bool s_is_down = false;
volatile unsigned long s_down_ms = 0;
bool s_long_press_handled = false;

bool pressed() { return gpio_get_level(config::kBootPin) == 0; }

void IRAM_ATTR onEdge(void*)
{
    const bool down = pressed();
    const unsigned long now =
        static_cast<unsigned long>(esp_timer_get_time() / 1000);
    portENTER_CRITICAL_ISR(&s_mux);
    if (down)
    {
        if (!s_is_down)
        {
            s_is_down = true;
            s_down_ms = now;
        }
    }
    else if (s_is_down)
    {
        const unsigned long held = now - s_down_ms;
        if (held >= config::kBootTapMinMs && held < config::kBootResetHoldMs)
        {
            if (s_tap_pending && now - s_tap_ms <= config::kBootDoubleTapMs)
            {
                s_tap_pending = false;
                s_double_pending = true;
            }
            else
            {
                s_tap_pending = true;
                s_tap_ms = now;
            }
        }
        s_is_down = false;
    }
    portEXIT_CRITICAL_ISR(&s_mux);
}

}  // namespace

void bootButtonInit()
{
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << config::kBootPin;
    io.mode = GPIO_MODE_INPUT;
    io.pull_up_en = GPIO_PULLUP_ENABLE;
    io.intr_type = GPIO_INTR_ANYEDGE;
    ESP_ERROR_CHECK(gpio_config(&io));
    ESP_ERROR_CHECK(gpio_install_isr_service(0));
    ESP_ERROR_CHECK(gpio_isr_handler_add(config::kBootPin, onEdge, nullptr));
}

BootTap bootButtonConsumeTap()
{
    BootTap tap = BootTap::kNone;
    portENTER_CRITICAL(&s_mux);
    if (s_double_pending)
    {
        s_double_pending = false;
        tap = BootTap::kDouble;
    }
    else if (s_tap_pending && !s_is_down &&
             millis() - s_tap_ms > config::kBootDoubleTapMs)
    {
        s_tap_pending = false;
        tap = BootTap::kSingle;
    }
    portEXIT_CRITICAL(&s_mux);
    return tap;
}

void bootButtonPollLongPress()
{
    // The ISR tracks the pressed state; this also covers a button already held
    // at boot (no edge to catch).
    if (!pressed())
    {
        s_long_press_handled = false;
        return;
    }
    portENTER_CRITICAL(&s_mux);
    if (!s_is_down)
    {
        s_is_down = true;
        s_down_ms = millis();
    }
    const unsigned long since = s_down_ms;
    portEXIT_CRITICAL(&s_mux);

    if (!s_long_press_handled && millis() - since >= config::kBootResetHoldMs)
    {
        s_long_press_handled = true;
        ESP_LOGI("boot", "BOOT held — resetting WiFi");
        wifiResetCredentialsAndReboot();
    }
}
