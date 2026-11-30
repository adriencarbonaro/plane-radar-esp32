#pragma once

#include <cstdint>

namespace services::portal
{

/** Form submitted by the browser. */
struct Form
{
    char ssid[33];
    char pass[65];
    /** false when latitude or longitude is missing or not a number. */
    bool has_location;
    double lat;
    double lon;
    bool miles;
    bool runways;
    /** false when the range is missing or not a number. */
    bool has_range;
    uint8_t range_index;
};

/** Starts the HTTP server (idempotent). The same server runs on the AP and the
 * LAN. */
bool start();

/** true = setup portal (AP): enables the captive redirect. */
void setCaptive(bool captive);

/**
 * Takes a pending form. The HTTP server runs in its own task and only queues
 * the form; the main task applies it, so NVS, Wi-Fi and the display are all
 * driven from a single task.
 */
bool takeForm(Form* out);

}  // namespace services::portal
