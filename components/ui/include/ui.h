#pragma once

/**
 * Screens of the device: setup and connection status, radar, nearest aircraft.
 * One task owns the display and LVGL; it follows the network state
 * (NET_EVENT) and the settings (SETTINGS_EVENT) and animates the current
 * screen with LVGL timers.
 */

#include <esp_err.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Starts the UI task (which initializes the display). Call once, after
 * settings_init() and net_init().
 */
esp_err_t ui_start(void);

/** Radius to fetch aircraft for (km): up to the screen rim at the current
 *  range. Safe from any task. */
float ui_fetch_radius_km(void);

#ifdef __cplusplus
}
#endif
