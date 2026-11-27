#pragma once

/** GPIO + interrupt setup; call once early in app_main(). */
void bootButtonInit();
enum class BootTap
{
    kNone,
    kSingle,
    kDouble
};
/**
 * Short taps latched by the interrupt. A single tap is only reported after
 * config::kBootDoubleTapMs, once a double tap has been ruled out.
 */
BootTap bootButtonConsumeTap();
/** Call regularly from the main task; triggers WiFi reset on long hold. */
void bootButtonPollLongPress();
