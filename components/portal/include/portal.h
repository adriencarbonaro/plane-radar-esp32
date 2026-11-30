#pragma once

/**
 * Settings web page, served on every interface: on the setup access point and
 * on the home network (http://<hostname>.local or the device's IP).
 *
 * Display settings submitted on the page are applied directly (settings
 * component). Wi-Fi credentials are posted as PORTAL_EVENT_CREDENTIALS for the
 * network manager to act on.
 *
 * Captive mode (setup access point only) adds a DNS server answering every name
 * with the device's address, and redirects unknown URLs to the page. Phones
 * probe a known URL right after joining a network; the redirect makes them
 * open the page by themselves ("Sign in to network"), and keeps them from
 * treating the access point as broken. Typing the address still works without
 * it.
 */

#include <esp_err.h>
#include <esp_event.h>

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Default address of the ESP-IDF access point interface. */
#define PORTAL_AP_IP "192.168.4.1"

ESP_EVENT_DECLARE_BASE(PORTAL_EVENT);

typedef enum
{
    /** A network was entered. Event data: portal_credentials_t. */
    PORTAL_EVENT_CREDENTIALS,
} portal_event_id_t;

typedef struct
{
    char ssid[33];
    /** Empty: keep the saved password (same network). */
    char pass[65];
} portal_credentials_t;

/** Starts the HTTP server. Idempotent. Needs the Wi-Fi driver initialized. */
esp_err_t portal_start(void);

/** Turns the catch-all DNS and the redirect of unknown URLs on or off. */
void portal_set_captive(bool captive);

#ifdef __cplusplus
}
#endif
